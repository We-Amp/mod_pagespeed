// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.

import { describe, expect, it } from "vitest";
import { toRatesPerSecond } from "./graph-series";
import type { GraphsView } from "./graphs-view";
import { mergeSavings, SAVINGS_LOG_VARIABLES, savingsFromLog } from "./savings-history";

const log = (graphs: Record<string, Array<number | null>>, timestamps: number[]): GraphsView => ({
  kind: "data",
  timestamps,
  graphs: Object.entries(graphs).map(([name, data]) => ({ name, data })),
});

describe("savingsFromLog", () => {
  it("rebuilds the module's series from the log; the optimizer's stays live only", () => {
    const v = savingsFromLog(
      log(
        {
          css_filter_total_bytes_saved: [100, 200],
          javascript_total_bytes_saved: [10, 20],
          image_rewrite_total_bytes_saved: [1, 2],
          css_served_original_bytes: [1000, 2000],
          css_served_optimized_bytes: [500, 900],
          javascript_served_original_bytes: [0, 0],
          javascript_served_optimized_bytes: [0, 0],
          image_served_original_bytes: [4000, 4000],
          image_served_optimized_bytes: [1000, 1000],
        },
        [600_000, 1_200_000],
      ),
    );
    expect(v.timestamps).toEqual([600, 1200]);
    expect(v.series[v.names.indexOf("module.bytes_saved")]).toEqual([111, 222]);
    expect(v.series[v.names.indexOf("optimizer.bytes_saved")]).toEqual([null, null]);
    expect(v.series[v.names.indexOf("module.delivered_original")]).toEqual([5000, 6000]);
    expect(v.series[v.names.indexOf("module.delivered_sent")]).toEqual([1500, 1900]);
  });

  it("a counter the log lacks is a gap, never zero", () => {
    const v = savingsFromLog(log({ image_rewrite_total_bytes_saved: [1, 2], css_served_original_bytes: [5, 6] }, [600_000, 1_200_000]));
    for (const s of v.series) expect(s).toEqual([null, null]);
  });

  it("no log: nothing", () => {
    expect(savingsFromLog(null).timestamps).toEqual([]);
    expect(savingsFromLog({ kind: "no-log" }).series.every((s) => s.length === 0)).toBe(true);
  });

  it("asks the log for every counter it reads", () => {
    expect(SAVINGS_LOG_VARIABLES).toContain("javascript_total_bytes_saved");
    expect(SAVINGS_LOG_VARIABLES).toContain("css_filter_total_bytes_saved");
    expect(SAVINGS_LOG_VARIABLES).toContain("image_served_optimized_bytes");
    expect(SAVINGS_LOG_VARIABLES.length).toBeLessThanOrEqual(64);
  });
});

describe("mergeSavings", () => {
  it("draws the logged history before the live samples, a live sample winning a tie", () => {
    const fromLog = savingsFromLog(
      log(
        {
          css_filter_total_bytes_saved: [0, 600],
          javascript_total_bytes_saved: [0, 0],
          image_rewrite_total_bytes_saved: [0, 0],
        },
        [600_000, 1_200_000],
      ),
    );
    const live = {
      names: ["module.bytes_saved", "optimizer.bytes_saved", "module.delivered_original", "module.delivered_sent"],
      timestamps: [1200, 1205],
      series: [[650, 700], [10, 20], [null, null], [null, null]],
    };
    const m = mergeSavings(fromLog, live);
    expect(m.timestamps).toEqual([600, 1200, 1205]);
    const saved = m.series[m.names.indexOf("module.bytes_saved")];
    expect(saved).toEqual([0, 650, 700]);
    expect(toRatesPerSecond(m.timestamps, saved)).toEqual([null, 650 / 600, 10]);
    expect(m.series[m.names.indexOf("optimizer.bytes_saved")]).toEqual([null, 10, 20]);
  });

  it("no live samples yet: the history alone", () => {
    const fromLog = savingsFromLog(log({ css_filter_total_bytes_saved: [1, 2] }, [1000, 2000]));
    expect(mergeSavings(fromLog, null).timestamps).toEqual([1, 2]);
  });
});

describe("the Savings chart's seams", () => {
  const fromLog = savingsFromLog(
    log(
      {
        css_filter_total_bytes_saved: [0, 600],
        javascript_total_bytes_saved: [0, 0],
        image_rewrite_total_bytes_saved: [0, 0],
      },
      [600_000, 1_200_000],
    ),
  );
  const names = ["module.bytes_saved", "optimizer.bytes_saved", "module.delivered_original", "module.delivered_sent"];
  it("a restart at the seam is a gap in the summed series", () => {
    const live = { names, timestamps: [1300, 1305], series: [[10, 20], [null, null], [null, null], [null, null]] };
    const m = mergeSavings(fromLog, live);
    const saved = m.series[m.names.indexOf("module.bytes_saved")];
    expect(toRatesPerSecond(m.timestamps, saved)).toEqual([null, 1, null, 2]);
  });
  it("a log sample inside the live tail is left out, so the optimizer's line has no hole", () => {
    const late = savingsFromLog(log({ css_filter_total_bytes_saved: [0, 1], javascript_total_bytes_saved: [0, 1], image_rewrite_total_bytes_saved: [0, 1] }, [600_000, 1_302_000]));
    const live = { names, timestamps: [1300, 1305], series: [[1, 2], [10, 20], [null, null], [null, null]] };
    const m = mergeSavings(late, live);
    expect(m.timestamps).toEqual([600, 1300, 1305]);
    expect(m.series[m.names.indexOf("optimizer.bytes_saved")]).toEqual([null, 10, 20]);
  });
});

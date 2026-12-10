// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.

/**
 * The Savings chart's history: the module's series rebuilt from the
 * statistics log, in SAVINGS_SERIES order, so the chart draws the logged
 * history on the first visit instead of waiting for live samples. The
 * optimizer's series is live only (the log does not carry it). A counter the
 * log lacks at a sample is a gap there, never zero: the live samples sum
 * every family, and a history summed over fewer would step up to meet them
 * and plot that step as savings.
 */

import { DELIVERED_FAMILIES, DELIVERED_VARIABLES } from "./delivered";
import type { Sample } from "./graph-series";
import type { GraphsView } from "./graphs-view";
import { moduleSavedAt } from "./graphs-curated";
import { SAVINGS_SERIES, type LiveSeriesView } from "./live-series";
import { mergeSeries, outsideLiveRuns } from "./merge-series";
import { MODULE_SAVINGS_FAMILIES } from "./savings";

/** Every counter the Savings page reads from the log: the delivered sizes and the rewrite-time savings. */
export const SAVINGS_LOG_VARIABLES: readonly string[] = [
  ...DELIVERED_VARIABLES,
  ...MODULE_SAVINGS_FAMILIES.map((f) => f.savedCounter),
];

const OWN = DELIVERED_FAMILIES.find((f) => f.key === "module") ?? DELIVERED_FAMILIES[0];

/** The log's samples as a view of the Savings group (timestamps in epoch seconds). */
export function savingsFromLog(view: GraphsView | null, liveFamilies?: ReadonlySet<string>): LiveSeriesView {
  const names = [...SAVINGS_SERIES];
  if (view === null || view.kind !== "data") return { names, timestamps: [], series: names.map(() => []) };
  const byName = new Map(view.graphs.map((g) => [g.name, g.data]));
  const timestamps = view.timestamps.map((t) => t / 1000);
  const at = (name: string, i: number): number | null => {
    const x = byName.get(name)?.[i] ?? null;
    return x === null || !Number.isFinite(x) ? null : x;
  };
  const sum = (names: readonly string[], i: number): number | null => {
    let total = 0;
    for (const name of names) {
      const x = at(name, i);
      if (x === null) return null;
      total += x;
    }
    return total;
  };
  const series: Sample[][] = names.map(() => []);
  timestamps.forEach((_, i) => {
    const row: Record<(typeof SAVINGS_SERIES)[number], Sample> = {
      "module.bytes_saved": moduleSavedAt((name) => at(name, i), liveFamilies),
      "optimizer.bytes_saved": null,
      "module.delivered_original": sum(OWN.types.map((t) => t.original), i),
      "module.delivered_sent": sum(OWN.types.map((t) => t.optimized), i),
    };
    names.forEach((name, k) => series[k].push(row[name]));
  });
  return { names, timestamps, series };
}

/** The log's history and the live samples on one time axis; a live sample wins a tie. */
export function mergeSavings(log: LiveSeriesView, live: LiveSeriesView | null): LiveSeriesView {
  const names = [...SAVINGS_SERIES];
  let timestamps: number[] = [];
  // The log outside the live tail's runs: inside one a log sample would be a hole in the optimizer's live-only line.
  const liveTimes = live === null ? [] : live.timestamps;
  const series = names.map((name) => {
    const k = log.names.indexOf(name);
    const j = live === null ? -1 : live.names.indexOf(name);
    const held = outsideLiveRuns(log.timestamps, k < 0 ? log.timestamps.map(() => null) : log.series[k], liveTimes);
    const merged = mergeSeries(
      held.timestamps,
      held.values,
      live === null ? [] : live.timestamps,
      live === null || j < 0 ? [] : live.series[j],
    );
    timestamps = merged.timestamps;
    return merged.values;
  });
  return { names, timestamps, series };
}

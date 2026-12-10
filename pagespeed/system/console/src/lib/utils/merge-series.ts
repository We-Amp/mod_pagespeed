// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.

/**
 * Merge the statistics log's history with the live ring buffer's tail into
 * one series. Both sides arrive as parallel timestamp/value arrays in epoch
 * seconds (the log's milliseconds are converted at the fetch boundary). The
 * union of both timestamp sets is sorted ascending; when both sides carry
 * the same second the live sample wins — it is fresher than the log entry
 * the module happened to write for that second. A null on either side is a
 * known gap (a counter missing from one log segment) and stays a gap.
 */

import type { Sample } from "./graph-series";
import { LIVE_BREAK_FACTOR, LIVE_POLL_SECONDS } from "./live-series";

export interface MergedSeries {
  /** Epoch seconds, ascending. */
  timestamps: number[];
  /** One value per timestamp; null is a gap. */
  values: Sample[];
  /** Epoch seconds of the oldest live sample, or null when log-only. */
  liveSince: number | null;
  /** True when the log contributed no points. */
  liveOnly: boolean;
}

export function mergeSeries(
  logTimestampsSec: readonly number[],
  logValues: readonly Sample[],
  liveTimestampsSec: readonly number[],
  liveValues: readonly Sample[],
): MergedSeries {
  const bySecond = new Map<number, Sample>();
  const logCount = Math.min(logTimestampsSec.length, logValues.length);
  for (let i = 0; i < logCount; i++) {
    bySecond.set(logTimestampsSec[i], logValues[i]);
  }
  let liveSince: number | null = null;
  const liveCount = Math.min(liveTimestampsSec.length, liveValues.length);
  for (let i = 0; i < liveCount; i++) {
    const t = liveTimestampsSec[i];
    bySecond.set(t, liveValues[i]); // a live sample wins a same-second tie
    if (liveSince === null || t < liveSince) liveSince = t;
  }
  const timestamps = [...bySecond.keys()].sort((a, b) => a - b);
  return {
    timestamps,
    values: timestamps.map((t) => bySecond.get(t) ?? null),
    liveSince,
    liveOnly: logCount === 0,
  };
}

/**
 * The suffix of the parallel arrays whose timestamp is at or after
 * `sinceSec`: the part of a series inside the selected range. The inputs
 * ascend, so the cut is one index; mismatched lengths are read to the
 * shorter one, and an empty window is two empty arrays.
 */
export function sliceSince(
  timestampsSec: readonly number[],
  values: readonly Sample[],
  sinceSec: number,
): { timestamps: number[]; values: Sample[] } {
  const n = Math.min(timestampsSec.length, values.length);
  let start = n;
  while (start > 0 && timestampsSec[start - 1] >= sinceSec) start--;
  return {
    timestamps: timestampsSec.slice(start, n),
    values: values.slice(start, n),
  };
}

/** Live samples further apart than this are a break in the live tail (a paused or hidden tab, a visit that ended): the log fills it. */
export const LIVE_RUN_GAP_SEC = LIVE_POLL_SECONDS * LIVE_BREAK_FACTOR;

/**
 * The log's samples outside the runs of the live tail. Inside a run (two
 * adjacent live samples at most `maxGapSec` apart) the live samples are
 * denser and carry every series, and a log sample there would only put in a
 * timestamp at which a series the log does not carry (the optimizer's) has
 * no value: a hole in its line. Between runs (the tab was hidden, or the
 * viewer left and came back) and before or after the tail, the log's
 * samples stay.
 */
export function outsideLiveRuns<T>(
  logTimestampsSec: readonly number[],
  logValues: readonly T[],
  liveTimestampsSec: readonly number[],
  maxGapSec: number = LIVE_RUN_GAP_SEC,
): { timestamps: number[]; values: T[] } {
  const n = Math.min(logTimestampsSec.length, logValues.length);
  const timestamps: number[] = [];
  const values: T[] = [];
  let j = 0;
  for (let i = 0; i < n; i++) {
    const t = logTimestampsSec[i];
    // The last live sample at or before t (both lists ascend).
    while (j + 1 < liveTimestampsSec.length && liveTimestampsSec[j + 1] <= t) j++;
    const a = liveTimestampsSec[j];
    const b = liveTimestampsSec[j + 1];
    const insideRun = a !== undefined && b !== undefined && a <= t && t <= b && b - a <= maxGapSec;
    if (!insideRun) {
      timestamps.push(t);
      values.push(logValues[i]);
    }
  }
  return { timestamps, values };
}

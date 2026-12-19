// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.

import { dateLabel } from "./chart-summary";
import { formatClock, formatHistorySpan } from "./format";
import { intervalLabel, type GraphsView } from "./graphs-view";

/** The selectable ranges in minutes, narrowest first. */
export const RANGE_MINUTES = [5, 15, 30, 60, 360, 1440, 10080] as const;

/** The range value that reads everything the statistics log holds. */
export const ALL_RECORDED = "all";

/** A range value's span in minutes: Infinity for "all recorded". */
export function rangeMinutesOf(value: string): number {
  return value === ALL_RECORDED ? Infinity : parseInt(value, 10);
}

/** True when the logged history has at least two points, enough to draw a line. */
export function hasHistory(view: GraphsView | null): boolean {
  return view !== null && view.kind === "data" && view.timestamps.length >= 2;
}

/** "Logged history: one sample every 10 min" from the log's own cadence; null when it has under two points. */
export function historyCadenceText(view: GraphsView | null): string | null {
  if (view === null || view.kind !== "data") return null;
  const every = intervalLabel(view.timestamps);
  return every === null ? null : `Logged history: one sample every ${every}`;
}

/**
 * The range a viewer who has not chosen one starts on: the narrowest that
 * holds every sample the statistics log has (up to the widest range). The
 * log is sampled every few minutes, so a short range shows a dot or two;
 * starting on the whole held history draws a line on the first visit.
 * `view` is a read of the widest range; null when it holds no history.
 */
export function defaultRangeMinutes(view: GraphsView | null, nowMs: number): number | null {
  if (!hasHistory(view) || view === null || view.kind !== "data") return null;
  const oldest = view.timestamps[0];
  const ageMinutes = (nowMs - oldest) / 60_000;
  return RANGE_MINUTES.find((m) => m >= ageMinutes) ?? RANGE_MINUTES[RANGE_MINUTES.length - 1];
}

/**
 * The oldest sample the statistics log holds, as far as this page knows:
 * set from the first read (the widest range), and moved later only when a
 * later read shows the log started over (its range reaches back past the
 * known oldest sample, and its first sample is newer). Null when unknown.
 */
export function nextLogOldest(prev: number | null, view: GraphsView | null, rangeStartMs: number, widest: boolean): number | null {
  const first = view !== null && view.kind === "data" && view.timestamps.length > 0 ? view.timestamps[0] : null;
  if (widest) return first;
  if (prev === null || rangeStartMs > prev) return prev;
  // The range covers the known oldest sample: what it holds now is the log.
  if (view === null || view.kind === "absent") return prev;
  return first;
}

/** A sample's time for the held note: "09:13:00" today, "Dec 17 09:13:00" on an earlier day. */
function sinceText(ms: number, nowMs: number): string {
  const sameDay = new Date(ms).toDateString() === new Date(nowMs).toDateString();
  return sameDay ? formatClock(ms) : `${dateLabel(ms / 1000)} ${formatClock(ms)}`;
}

/**
 * A note when the selected range is not filled by logged samples. With the
 * log's oldest sample known (`logOldestMs`, see nextLogOldest) and inside
 * the range: "The statistics log holds 1 h 10 min of history (since
 * 09:13:00), less than this range." Otherwise
 * only what this reply shows: "This range has logged samples since
 * 09:13:00." — never a claim about the whole log. Null when the samples
 * fill the range to within one logging interval, or there is no history.
 */
export function heldSpanText(view: GraphsView | null, rangeMinutes: number, nowMs: number, logOldestMs: number | null = null): string | null {
  if (!Number.isFinite(rangeMinutes) || !hasHistory(view) || view === null || view.kind !== "data") return null;
  const ts = view.timestamps;
  const oldest = ts[0];
  const rangeStart = nowMs - rangeMinutes * 60_000;
  const interval = (ts[ts.length - 1] - oldest) / (ts.length - 1);
  if (oldest - rangeStart <= Math.max(interval, 60_000)) return null;
  if (logOldestMs !== null && Math.abs(logOldestMs - oldest) < 1_000) {
    const span = formatHistorySpan((nowMs - oldest) / 1000);
    const lead = span.startsWith("About ") ? `about ${span.slice(6)}` : span;
    return `The statistics log holds ${lead} of history (since ${sinceText(oldest, nowMs)}), less than this range.`;
  }
  return `This range has logged samples since ${sinceText(oldest, nowMs)}.`;
}

/**
 * Where a web server restart falls on a chart, in epoch seconds. The log
 * does not record start times: a restart shows as a cumulative counter that
 * went down, so each decrease in `raw` (any of the given series) marks the
 * sample after it. The current process's start (`processStartSec`, from the
 * live statistics) is added when it lies inside the drawn span. When it falls
 * in the interval that ends at a decrease marker, both are the same restart:
 * the marker moves to the start's time, so every graph names one time. A
 * start on a sample's time belongs to the interval that ends there. A start
 * a little after a decrease marker, before the next sample and within a
 * quarter of the interval that ends at the marker, is that marker's restart
 * read from a slightly later clock and is not added; later than that, it is
 * a second restart and gets its own marker.
 */
export function restartTimes(
  timestamps: readonly number[],
  raw: ReadonlyArray<ReadonlyArray<number | null>>,
  processStartSec: number | null = null,
): number[] {
  const out: number[] = [];
  const startOk = processStartSec !== null && Number.isFinite(processStartSec);
  let startMarked = false;
  // The sample indexes whose decrease is marked at the sample's own time.
  const atSample: number[] = [];
  for (let i = 1; i < timestamps.length; i++) {
    const dropped = raw.some((s) => {
      const a = s[i - 1];
      const b = s[i];
      return a !== null && a !== undefined && b !== null && b !== undefined && b < a;
    });
    if (!dropped) continue;
    if (startOk && !startMarked && timestamps[i - 1] <= processStartSec && processStartSec <= timestamps[i]) {
      out.push(processStartSec);
      startMarked = true;
    } else {
      out.push(timestamps[i]);
      atSample.push(i);
    }
  }
  const n = timestamps.length;
  if (startOk && !startMarked && n >= 2) {
    const first = timestamps[0];
    const last = timestamps[n - 1];
    const sameRestart = atSample.some(
      (i) =>
        timestamps[i] <= processStartSec &&
        (i + 1 >= n || processStartSec < timestamps[i + 1]) &&
        processStartSec - timestamps[i] <= (timestamps[i] - timestamps[i - 1]) / 4,
    );
    if (processStartSec > first && processStartSec <= last && !sameRestart) out.push(processStartSec);
  }
  return out.sort((a, b) => a - b);
}

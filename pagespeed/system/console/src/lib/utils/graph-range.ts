// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.

import { formatClock, formatHistorySpan } from "./format";
import { intervalLabel, type GraphsView } from "./graphs-view";

/** The selectable ranges in minutes, narrowest first. */
export const RANGE_MINUTES = [5, 15, 30, 60, 360, 1440] as const;

/** True when the logged history has at least two points, enough to draw a line. */
export function hasHistory(view: GraphsView | null): boolean {
  return view !== null && view.kind === "data" && view.timestamps.length >= 2;
}

/** "History every 10 min" from the log's own cadence; null when it has under two points. */
export function historyCadenceText(view: GraphsView | null): string | null {
  if (view === null || view.kind !== "data") return null;
  const every = intervalLabel(view.timestamps);
  return every === null ? null : `History every ${every}`;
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
  if (!hasHistory(view) || view === null || view.kind !== "data") return null;
  const ts = view.timestamps;
  const oldest = ts[0];
  const rangeStart = nowMs - rangeMinutes * 60_000;
  const interval = (ts[ts.length - 1] - oldest) / (ts.length - 1);
  if (oldest - rangeStart <= Math.max(interval, 60_000)) return null;
  if (logOldestMs !== null && Math.abs(logOldestMs - oldest) < 1_000) {
    const span = formatHistorySpan((nowMs - oldest) / 1000);
    const lead = span.startsWith("About ") ? `about ${span.slice(6)}` : span;
    return `The statistics log holds ${lead} of history (since ${formatClock(oldest)}), less than this range.`;
  }
  return `This range has logged samples since ${formatClock(oldest)}.`;
}

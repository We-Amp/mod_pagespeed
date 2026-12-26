// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.

/** "Since when" labels for headline numbers; see sinceLabel. */

import type { DaemonStatsResponse } from "../api/types";
import { formatHistorySpan, formatIsoTitle } from "./format";

/** Windows younger than this are "warming up": percentages are withheld. */
export const WARMUP_MS = 15 * 60_000;

/** How far ahead of the sample a start may sit and still be believed. */
const FUTURE_TOLERANCE_MS = 5 * 60_000;

export interface SinceLabel {
  text: string;
  /** ISO timestamp for a tooltip, or null when the base is unknown. */
  iso: string | null;
  warming: boolean;
}

/** A relative "since …" label for a start time: "since 5 min", "since 3 h",
 * "since 2 d" — or "since restart or reload" when the start is unknown (absent,
 * non-finite, zero or below) or in the future by more than five minutes
 * (a start slightly ahead is clock skew between hosts and still labels;
 * further ahead is not a believable start). */
export function sinceLabel(
  startMs: number | null | undefined,
  nowMs: number,
): SinceLabel {
  const start =
    typeof startMs === "number" && Number.isFinite(startMs) && startMs > 0 ? startMs : null;
  if (start === null || start > nowMs + FUTURE_TOLERANCE_MS) {
    return { text: "since restart or reload", iso: null, warming: false };
  }
  const ageMs = Math.max(0, nowMs - start);
  let text: string;
  if (ageMs < 60_000) text = "since 1 min";
  else if (ageMs < 60 * 60_000) text = `since ${Math.floor(ageMs / 60_000)} min`;
  else if (ageMs < 24 * 60 * 60_000) text = `since ${Math.floor(ageMs / 3_600_000)} h`;
  else text = `since ${Math.floor(ageMs / 86_400_000)} d`;
  return { text, iso: formatIsoTitle(start), warming: ageMs < WARMUP_MS };
}

/**
 * What the web server did when the module's counters began to count: a
 * configuration reload starts them again too, and leaves the server up.
 */
export type StartedWord = "started" | "reloaded" | "started or reloaded";

/**
 * StartedWord from the module's gauges: `server_start_ms` (the start of the
 * server itself, 0 when unknown) and `server_reload_generation` (0 after a
 * start, one more per reload). A module without them does not tell the two
 * apart and reads "started".
 */
export function startedWord(vars: Readonly<Record<string, unknown>> | null | undefined): StartedWord {
  const start = vars?.server_start_ms;
  const reloads = vars?.server_reload_generation;
  if (start === undefined && reloads === undefined) return "started";
  if (typeof start !== "number" || !(start > 0) || typeof reloads !== "number") return "started or reloaded";
  return reloads > 0 ? "reloaded" : "started";
}

/** Whose start a counter's time base begins at. */
export type SinceEvent = "web server" | ServeClockEvent;

/** What the optimizer's serve counters count from; see serveClock. */
export type ServeClockEvent = "optimizer" | "optimizer's counters";

export interface ServeClock {
  event: ServeClockEvent;
  /** Epoch milliseconds; null when unknown. */
  startMs: number | null;
}

/**
 * Since when the optimizer's serve counters (savings, savings per host,
 * request classes) count. They survive a restart of an optimizer that
 * reports `counters_since_ms`; those of an older one start over with it, at
 * `started_at_ms`. The counts of the optimizer's own work, and whether it
 * restarted, always go by `started_at_ms`.
 */
export function serveClock(
  stats: Pick<DaemonStatsResponse, "counters_since_ms" | "started_at_ms"> | null | undefined,
): ServeClock {
  const time = (v: unknown): number | null => (typeof v === "number" && Number.isFinite(v) && v > 0 ? v : null);
  const since = time(stats?.counters_since_ms);
  if (since !== null) return { event: "optimizer's counters", startMs: since };
  return { event: "optimizer", startMs: time(stats?.started_at_ms) };
}

/**
 * A figure's time base, the console's one "since" sentence, to the minute,
 * with the history span's rounding: "Since the web server started 6 h 50 min
 * ago", "Since the optimizer started about 7 h ago", "… under 1 min ago";
 * "Since the optimizer last started" when the start is unknown.
 */
export function sinceSentence(label: SinceLabel | null, event: SinceEvent, nowMs: number, started: StartedWord = "started"): string {
  const start = label === null || label.iso === null ? NaN : Date.parse(label.iso);
  if (!Number.isFinite(start)) return `Since the ${event} last started`;
  return `Since the ${event} ${started} ${agoPhrase(start, nowMs)}`;
}

/** How long something has run, "about 2 d 4 h", in agoPhrase's rounding, so the two agree on one page; an em dash when unknown. */
export function uptimeText(seconds: number | null | undefined): string {
  if (seconds === null || seconds === undefined || !Number.isFinite(seconds) || seconds < 0) return "—";
  return agoPhrase(0, seconds * 1000).replace(/ ago$/, "");
}

/**
 * How long ago a counter's window began, in the one form every page uses
 * for it: "about 1 h 30 min ago", "3 h ago", "under 1 min ago" (the
 * history span's rounding, never floored to the hour).
 */
export function agoPhrase(startMs: number, nowMs: number): string {
  const ageS = Math.max(0, nowMs - startMs) / 1000;
  if (ageS < 60) return "under 1 min ago";
  const span = formatHistorySpan(ageS);
  return `${span.charAt(0).toLowerCase()}${span.slice(1)} ago`;
}

/**
 * The one line that says the web server and the optimizer keep separate
 * clocks: each card counts from its own source's start. Null unless both
 * starts are known.
 */
export function twoClocksNote(moduleStartMs: number | null, optimizer: ServeClock, nowMs: number, started: StartedWord = "started"): string | null {
  if (moduleStartMs === null || optimizer.startMs === null) return null;
  return (
    `The web server and the optimizer count from their own starts: the web server ${started} ${agoPhrase(moduleStartMs, nowMs)}, ` +
    `the ${optimizer.event} ${agoPhrase(optimizer.startMs, nowMs)}. Each card says which one it counts from.`
  );
}

// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.

// Which window a headline figure of the module's saving is stated over. The
// module's counters start over when the web server starts, so for a while
// after each start (a restart, a reload, the nightly rotation) the figure
// "since the web server started" is a few bytes or a share under 1%: true,
// but no headline. The statistics log keeps counting across starts, so
// while the figure since the start is young the last 24 hours lead, named
// as such, and the figure since the start follows. Without a log a young
// figure that is still near zero is "too early", with its bytes in the
// context, never as the headline; past that, a figure over too few
// originals is "not enough traffic yet". While the log has not answered,
// a near-zero figure waits for it ("reading").

import type { ConsoleResponse } from "$lib/api/types";
import { isBusyAnswer } from "$lib/api/poller";
import type { DeliveredFigure } from "./delivered";
import { DELIVERED_VARIABLES, figure } from "./delivered";
import { graphsView, isGraphsAbsent, isStatisticsLogOff, type GraphsView } from "./graphs-view";
import { PERIOD_SLACK_MS, type RecentPeriod } from "./ledger";

/** A figure since the start is young for this long after the start. */
export const YOUNG_MS = 30 * 60_000;
/** A figure over fewer originals than this is young. */
export const YOUNG_ORIGINAL_BYTES = 1024 * 1024;
/** A figure under this share smaller is young. */
export const YOUNG_PERCENT = 1;

/** Says little as a headline: nothing sent, under YOUNG_ORIGINAL_BYTES of originals, or under YOUNG_PERCENT smaller. */
export function nearZeroFigure(f: DeliveredFigure | null): boolean {
  if (f === null || !f.counted) return true;
  if (f.original < YOUNG_ORIGINAL_BYTES) return true;
  // A larger result is not near zero: it is a figure to state.
  if (f.direction === "larger") return false;
  return !(f.percent !== null && f.percent >= YOUNG_PERCENT);
}

/** Under YOUNG_MS since the start, or near zero. */
export function youngFigure(f: DeliveredFigure | null, startMs: number | null, at: number): boolean {
  return nearZeroFigure(f) || (startMs !== null && at - startMs < YOUNG_MS);
}

/** The last 24 hours from the statistics log: the module's figure, and the optimizer's cache's. */
export interface LoggedDay {
  module: DeliveredFigure;
  cache: DeliveredFigure | null;
}

/** The log's last 24 hours, where the log covers them and the module counted in them; else null. */
export function loggedDay(periods: readonly RecentPeriod[] | null | undefined): LoggedDay | null {
  const day = periods?.find((p) => p.key === "day");
  if (day === undefined || day.kind !== "covered" || day.module === null || !day.module.counted) return null;
  return { module: day.module, cache: day.cache !== null && day.cache.counted ? day.cache : null };
}

export type HeadlineWindow =
  /** The figure since the start: not young, or nothing better to state. */
  | { kind: "since-start" }
  /** The last 24 hours from the log lead; the figure since the start follows. */
  | { kind: "day"; day: LoggedDay }
  /** Young, near zero and no log figure: too early, the bytes in the context only. */
  | { kind: "too-early" }
  /** Past YOUNG_MS, under YOUNG_ORIGINAL_BYTES of originals and no log figure: not enough traffic yet, the bytes in the context only. */
  | { kind: "little-traffic" }
  /** The same few bytes, under YOUNG_PERCENT smaller, over at least SETTLED_PAGES pages: traffic will not change it, there is little left to save. */
  | { kind: "little-left" }
  /** As "little-left", but something the operator can act on holds savings back: that is named instead ("Domain not authorized (12)"). */
  | { kind: "held-back"; by: string }
  /** Near zero while the log has not answered yet: nothing leads until it has. */
  | { kind: "reading" };

/** From this many HTML pages through the module on, too few bytes are not for want of traffic. */
export const SETTLED_PAGES = 100;

/** The HTML pages the module processed since it started counting; 0 when not reported. */
export function pagesProcessed(vars: Record<string, unknown> | null): number {
  const n = vars?.total_rewrite_count;
  return typeof n === "number" && Number.isFinite(n) ? n : 0;
}

/** What the module sent was under YOUNG_PERCENT smaller, over enough pages to say so. */
function littleLeft(f: DeliveredFigure, pages: number): boolean {
  return pages >= SETTLED_PAGES && f.direction !== "larger" && (f.percent === null || f.percent < YOUNG_PERCENT);
}

/**
 * The window to lead with. A young figure (YOUNG_MS, YOUNG_ORIGINAL_BYTES,
 * YOUNG_PERCENT) gives way to the log's last 24 hours when the log counted
 * more originals in them and its day is not near zero itself. Otherwise a
 * near-zero figure is never the headline: while the log has not answered
 * (`logPending`) it waits for it; under YOUNG_MS since the start it is "too
 * early"; past that, under YOUNG_ORIGINAL_BYTES of originals it is "not
 * enough traffic yet", or, under YOUNG_PERCENT smaller after SETTLED_PAGES
 * pages, "little left to save", unless `heldBy` names something that holds
 * savings back. A figure that counted nothing (no figure at all) and
 * one over more originals that is under YOUNG_PERCENT smaller past YOUNG_MS
 * (the server's steady state) keep their own window.
 */
export function headlineWindow(
  f: DeliveredFigure | null,
  startMs: number | null,
  at: number,
  day: LoggedDay | null,
  logPending = false,
  /** The day's figure to weigh: the module's, or (cacheHeadlineWindow) the optimizer's cache's. */
  pick: (d: LoggedDay) => DeliveredFigure | null = (d) => d.module,
  /** The pages behind the module's figure (pagesProcessed); 0 when unknown, or for the optimizer's cache's. */
  pages = 0,
  /** What holds savings back, as "Domain not authorized (12)" (heldBackBy); null when nothing the operator can act on does. */
  heldBy: string | null = null,
): HeadlineWindow {
  if (!youngFigure(f, startMs, at)) return { kind: "since-start" };
  const logged = day === null ? null : pick(day);
  if (day !== null && logged !== null && !nearZeroFigure(logged) && logged.original > (f?.counted ? f.original : 0)) return { kind: "day", day };
  const nearZero = nearZeroFigure(f);
  if (logPending && nearZero) return { kind: "reading" };
  if (f === null || !f.counted || !nearZero) return { kind: "since-start" };
  if (startMs !== null && at - startMs < YOUNG_MS) return { kind: "too-early" };
  if (f.original < YOUNG_ORIGINAL_BYTES) {
    if (!littleLeft(f, pages)) return { kind: "little-traffic" };
    return heldBy === null ? { kind: "little-left" } : { kind: "held-back", by: heldBy };
  }
  return { kind: "since-start" };
}

/**
 * The window the optimizer's cache's figure is stated over. While the
 * module's figure leads with the log's last 24 hours, the cache's follows
 * it, as the sentence states both over that day, unless the cache's figure
 * over that day is itself near zero: then, as otherwise, the cache's own
 * figure since the start gets the same rule as the module's: young or near
 * zero, it gives way to the log's last 24 hours of the cache, the log being
 * read, too early or not enough traffic yet, never the near-zero figure.
 */
export function cacheHeadlineWindow(
  cache: DeliveredFigure | null,
  moduleWindow: HeadlineWindow,
  startMs: number | null,
  at: number,
  periods: readonly RecentPeriod[] | null | undefined,
  logPending = false,
): HeadlineWindow {
  if (moduleWindow.kind === "day" && (moduleWindow.day.cache === null || !nearZeroFigure(moduleWindow.day.cache))) return moduleWindow;
  // The log's day for the cache, also where the module counted nothing in it.
  const p = periods?.find((x) => x.key === "day");
  const day: LoggedDay | null =
    p === undefined || p.kind !== "covered" || p.cache === null || !p.cache.counted ? null : { module: p.module ?? figure(0, 0), cache: p.cache };
  return headlineWindow(cache, startMs, at, day, logPending, (d) => d.cache);
}

/** The window's words in a tile or a sentence. */
export const LAST_DAY_WINDOW = "over the last 24 hours, from the statistics log";
/** What a tile or a sentence says in place of a near-zero figure while the log has not answered yet. */
export const READING_LOG_TEXT = "Reading the statistics log for the last 24 hours.";

/** How often the log is read again, how far back, and in what steps. */
export const LOG_REFETCH_MS = 15 * 60_000;
export const LOG_SPAN_MS = 7 * 24 * 3_600_000 + PERIOD_SLACK_MS;
export const LOG_STEP_MS = 10 * 60_000;

/**
 * The statistics log of the delivered sizes, for the last day and week: read
 * when a page opens and then at most every LOG_REFETCH_MS. `view` is null
 * until an answer; a log that is off or absent is said once; a busy first
 * read is tried again on the next call; another failure keeps what was read.
 */
export class RecentLogReader {
  view: GraphsView | null = null;
  /** When the last good answer came, epoch ms; 0 before one. */
  readAt = 0;
  /** False until the first read has answered or failed; a busy answer is no answer yet. */
  settled = false;
  private fetchedAt = -Infinity;
  constructor(
    private readonly read: (range: { start: number; end: number; granularity_ms: number }, names: readonly string[]) => Promise<ConsoleResponse>,
    private readonly now: () => number = Date.now,
  ) {}

  async refresh(): Promise<GraphsView | null> {
    if (this.now() - this.fetchedAt < LOG_REFETCH_MS) return this.view;
    this.fetchedAt = this.now();
    try {
      const end = this.now();
      this.view = graphsView(await this.read({ start: end - LOG_SPAN_MS, end, granularity_ms: LOG_STEP_MS }, DELIVERED_VARIABLES));
      this.readAt = this.now();
      this.settled = true;
    } catch (e) {
      if (e instanceof Error && isStatisticsLogOff(e)) this.view = { kind: "no-log" };
      else if (e instanceof Error && isGraphsAbsent(e)) this.view = { kind: "absent", detail: "" };
      else if (e instanceof Error && isBusyAnswer(e) && this.view === null) {
        this.fetchedAt = -Infinity;
        return this.view;
      }
      this.settled = true;
    }
    return this.view;
  }
}

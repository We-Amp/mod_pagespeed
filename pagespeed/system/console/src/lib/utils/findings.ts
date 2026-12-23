// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.

/** The findings service's pure parts (findings.svelte.ts holds the state). */

import { SEEDED_COUNTERS, SHELL_SAMPLE_MS, type LogReading } from "$lib/alerts";
import type { AdminApiClient } from "$lib/api/client";
import type { ConsoleResponse } from "$lib/api/types";
import { graphsView } from "$lib/utils/graphs-view";
import { MESSAGE_WINDOW_SECONDS } from "$lib/utils/message-groups";
import type { OverviewApi } from "$lib/utils/overview";

/** How often the shell samples for findings off the Overview: the cadence the findings' gap rule allows for. */
export const FINDINGS_INTERVAL_MS = SHELL_SAMPLE_MS;

/** Under the findings when the statistics log seeded none of them. */
export const FINDINGS_COVER_TEXT = "Findings cover the time this console has been open.";

/** The accessible count beside "Overview": "1 finding needs action", "2 findings need action". */
export function findingsCountText(n: number): string {
  return n === 1 ? "1 finding needs action" : `${n.toLocaleString("en-US")} findings need action`;
}

/**
 * The Overview's reads as the shell makes them: a leaf answered within
 * `maxAgeMs` (by any page), with a body or an error, is reused, not asked
 * again. With `reuseErrors` false only a body is reused, so a retry after a
 * failure always asks again.
 */
export function sharedReads(
  api: Pick<AdminApiClient, "recentReply" | "getStats" | "daemonHealth" | "daemonStats" | "getMessageGroups">,
  maxAgeMs: number,
  reuseErrors = true): OverviewApi {
  const reuse = <T>(path: string, read: () => Promise<T>): Promise<T> => {
    const hit = api.recentReply<T>(path, maxAgeMs);
    if (hit === undefined || (!reuseErrors && "error" in hit)) return read();
    return "error" in hit ? Promise.reject(hit.error) : Promise.resolve(hit.data);
  };
  const groups = new URLSearchParams({ grouped: "1", window_s: String(MESSAGE_WINDOW_SECONDS) });
  return {
    getStats: () => reuse("/stats_json", () => api.getStats()),
    daemonHealth: () => reuse("/v1/daemon/health", () => api.daemonHealth()),
    daemonStats: () => reuse("/v1/daemon/stats", () => api.daemonStats()),
    getMessageGroups: (windowSeconds) =>
      windowSeconds === MESSAGE_WINDOW_SECONDS
        ? reuse(`/message_history?${groups.toString()}`, () => api.getMessageGroups(windowSeconds))
        : api.getMessageGroups(windowSeconds),
  };
}

/** The seeded counters' readings in a statistics-history reply, oldest first (a gap is left out). */
export function logReadings(body: ConsoleResponse | unknown): LogReading[] {
  const view = graphsView(body);
  if (view.kind !== "data") return [];
  const series = view.graphs.filter((g) => SEEDED_COUNTERS.includes(g.name));
  return view.timestamps.map((at_ms, i) => {
    const counters: Record<string, number> = {};
    for (const g of series) {
      const v = g.data[i];
      if (typeof v === "number") counters[g.name] = v;
    }
    return { at_ms, counters };
  });
}

/** Where the seed may come from: what the console knows about itself and this session. */
export interface SeedConditions {
  /** The whole-server console (the statistics log is whole-server). */
  isGlobal: boolean;
  /** PublicAdminAccess is on: a showcase visitor's load reads no history. */
  publicByConfig: boolean;
  /** A page already read the history in this browser session. */
  historyReadThisSession: boolean;
  /** The latest history answer in this tab, when a page read one. */
  reusable: ConsoleResponse | undefined;
}

/**
 * What the seed does: nothing on a per-host or public console; reuse a
 * page's answer when this tab has one; nothing when the history was read
 * earlier in this session without an answer here; else one narrow read.
 */
export function seedPlan(c: SeedConditions): "none" | "reuse" | "read" {
  if (!c.isGlobal || c.publicByConfig) return "none";
  if (c.reusable !== undefined) return "reuse";
  return c.historyReadThisSession ? "none" : "read";
}

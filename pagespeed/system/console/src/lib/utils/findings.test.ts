// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.

import { describe, expect, it } from "vitest";
import { ApiError } from "$lib/api/client";
import { FINDINGS_INTERVAL_MS, findingsCountText, logReadings, seedPlan, sharedReads } from "./findings";

describe("the shell's findings reads", () => {
  it("reads every 30 s off the Overview", () => {
    expect(FINDINGS_INTERVAL_MS).toBe(30_000);
  });

  it("reuses a leaf a page answered within the interval and asks for the rest", async () => {
    const asked: string[] = [];
    const failed = new ApiError(500, "broken");
    const recent: Record<string, unknown> = {
      "/stats_json": { data: { variables: { a: 1 } } },
      "/message_history?grouped=1&window_s=900": { data: { groups: [] } },
      "/v1/daemon/stats": { error: failed },
    };
    const api = {
      recentReply: (path: string, maxAgeMs: number) => {
        expect(maxAgeMs).toBe(30_000);
        return recent[path];
      },
      getStats: async () => (asked.push("stats"), { variables: {} }),
      daemonHealth: async () => (asked.push("health"), { status: "ok" }),
      daemonStats: async () => (asked.push("daemon-stats"), {}),
      getMessageGroups: async () => (asked.push("messages"), { groups: [] }),
    };
    const reads = sharedReads(api as never, FINDINGS_INTERVAL_MS);
    expect(await reads.getStats()).toEqual({ variables: { a: 1 } });
    await reads.daemonHealth();
    // An error answer within the interval is an answer: reused, not asked again.
    await expect(reads.daemonStats()).rejects.toBe(failed);
    await reads.getMessageGroups?.(900);
    expect(asked).toEqual(["health"]);
  });

  it("a retry reuses a recent body but asks again after a failure", async () => {
    const asked: string[] = [];
    const recent: Record<string, unknown> = {
      "/stats_json": { data: { variables: { a: 1 } } },
      "/v1/daemon/stats": { error: new ApiError(503, "busy") },
    };
    const api = {
      recentReply: (path: string) => recent[path],
      getStats: async () => (asked.push("stats"), { variables: {} }),
      daemonHealth: async () => (asked.push("health"), { status: "ok" }),
      daemonStats: async () => (asked.push("daemon-stats"), { cache: {} }),
      getMessageGroups: async () => (asked.push("messages"), { groups: [] }),
    };
    const reads = sharedReads(api as never, 1000, false);
    expect(await reads.getStats()).toEqual({ variables: { a: 1 } });
    expect(await reads.daemonStats()).toEqual({ cache: {} });
    expect(asked).toEqual(["daemon-stats"]);
  });

  it("names the count beside Overview in words", () => {
    expect(findingsCountText(1)).toBe("1 finding needs action");
    expect(findingsCountText(2)).toBe("2 findings need action");
  });
});

describe("the statistics-log seed", () => {
  const base = { isGlobal: true, publicByConfig: false, historyReadThisSession: false, reusable: undefined };

  it("reads once on a private whole-server console", () => {
    expect(seedPlan(base)).toBe("read");
  });

  it("never reads on a per-host console or on one public by configuration", () => {
    expect(seedPlan({ ...base, isGlobal: false })).toBe("none");
    expect(seedPlan({ ...base, publicByConfig: true })).toBe("none");
    expect(seedPlan({ ...base, publicByConfig: true, reusable: { timestamps: [] } })).toBe("none");
  });

  it("reuses a page's history answer, and reads nothing when the history was read earlier in this session", () => {
    expect(seedPlan({ ...base, reusable: { timestamps: [] } })).toBe("reuse");
    expect(seedPlan({ ...base, historyReadThisSession: true })).toBe("none");
  });

  it("takes the seeded counters from a history reply, gaps left out", () => {
    const body = {
      timestamps: [1000, 2000],
      graphs: [
        { name: "image_rewrites_dropped_due_to_load", data: [1, null] },
        { name: "ipro_daemon_served", data: [5, 6] },
        { name: "num_flushes", data: [9, 9] },
      ],
    };
    expect(logReadings(body)).toEqual([
      { at_ms: 1000, counters: { image_rewrites_dropped_due_to_load: 1, ipro_daemon_served: 5 } },
      { at_ms: 2000, counters: { ipro_daemon_served: 6 } },
    ]);
    expect(logReadings({})).toEqual([]);
    expect(logReadings({ error: "off" })).toEqual([]);
  });
});

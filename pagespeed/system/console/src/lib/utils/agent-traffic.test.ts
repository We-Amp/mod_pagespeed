// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.

import { describe, expect, it } from "vitest";
import { AGENT_TRAFFIC_VARIABLES, agentTrafficView } from "./agent-traffic";
import { STAT_DESCRIPTIONS } from "$lib/data/stat-descriptions";

describe("agentTrafficView", () => {
  it("is null without the counters or before the first counted page", () => {
    expect(agentTrafficView(null)).toBeNull();
    expect(agentTrafficView({})).toBeNull();
    expect(
      agentTrafficView({
        daemon_html_agent_class_c1: 0,
        daemon_html_agent_class_c3: 0,
        daemon_html_agent_class_c4: 0,
      }),
    ).toBeNull();
  });

  it("gives counts and shares that add up to the counted pages", () => {
    const view = agentTrafficView({
      daemon_html_agent_class_c1: 0,
      daemon_html_agent_class_c3: 25,
      daemon_html_agent_class_c4: 75,
      daemon_html_agent_class_c1_not_ready: 3,
    });
    expect(view).not.toBeNull();
    expect(view!.total).toBe(100);
    expect(view!.rows.map((r) => [r.key, r.count, r.percent])).toEqual([
      ["signed", 0, 0],
      ["known", 25, 25],
      ["other", 75, 75],
    ]);
  });

  it("treats a missing or junk counter as zero", () => {
    const view = agentTrafficView({ daemon_html_agent_class_c4: 4, daemon_html_agent_class_c3: Number.NaN });
    expect(view!.total).toBe(4);
    expect(view!.rows.find((r) => r.key === "known")!.count).toBe(0);
  });

  it("reads counters the statistics page describes", () => {
    for (const name of Object.values(AGENT_TRAFFIC_VARIABLES)) {
      expect(STAT_DESCRIPTIONS[name]).toMatch(/HTML page/);
    }
  });
});

// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.

import { describe, expect, it } from "vitest";
import {
  AGENT_LOOKUP_VARIABLES,
  AGENT_TRAFFIC_NOTE,
  AGENT_TRAFFIC_VARIABLES,
  agentLookupLine,
  agentTrafficView,
  SIGNATURES_NOT_CHECKED,
  SIGNATURES_NOT_SEEN,
  signatureNote,
  signaturesChecked,
} from "./agent-traffic";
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

describe("the card's rows and note", () => {
  it("names the three classes and says how agents are recognized", () => {
    const view = agentTrafficView({ daemon_html_agent_class_c1: 1, daemon_html_agent_class_c3: 2, daemon_html_agent_class_c4: 3 });
    expect(view!.rows.map((r) => r.label)).toEqual(["Signed AI agents", "Known AI agents (by User-Agent)", "Other visitors"]);
    expect(AGENT_TRAFFIC_NOTE).toBe(
      "HTML pages by who asked. Agents are recognized by User-Agent, and where the server checks them by a verified " +
        "Web Bot Auth signature. Turn off with `AgentClassCounters off`.",
    );
  });
});

describe("agentLookupLine", () => {
  it("gives the HTML cache hit rate for agents over the pages looked up", () => {
    expect(agentLookupLine({ daemon_html_lookup_served_agent: 8042, daemon_html_lookup_miss_agent: 6067 })).toBe(
      "HTML cache hit rate for AI agents (signed or known by User-Agent): 57% of 14,109 pages looked up",
    );
    expect(agentLookupLine({ daemon_html_lookup_served_agent: 0, daemon_html_lookup_miss_agent: 1 })).toBe(
      "HTML cache hit rate for AI agents (signed or known by User-Agent): 0% of 1 page looked up",
    );
  });

  it("is null before the first lookup, without the counters, or with class counting off (all zero)", () => {
    expect(agentLookupLine(null)).toBeNull();
    expect(agentLookupLine({})).toBeNull();
    expect(agentLookupLine({ daemon_html_lookup_served_agent: 0, daemon_html_lookup_miss_agent: 0 })).toBeNull();
    // Browser lookups do not make an agent line.
    expect(agentLookupLine({ daemon_html_lookup_served_browser: 9, daemon_html_lookup_miss_browser: 9 })).toBeNull();
  });

  it("reads counters the statistics page describes", () => {
    for (const name of Object.values(AGENT_LOOKUP_VARIABLES)) expect(STAT_DESCRIPTIONS[name]).toMatch(/AgentClassCounters off/);
    expect(STAT_DESCRIPTIONS.web_bot_auth_key_directory_fetch_disabled).toMatch(/key-directory fetches are off/);
  });
});

describe("signaturesChecked", () => {
  const config = (webBotAuth?: string) =>
    `Version: 14: on\n\nOptions\n${webBotAuth === undefined ? "" : `  WebBotAuth (wba)   ${webBotAuth}\n`}`;
  it("reads WebBotAuth from the configuration", () => {
    expect(signaturesChecked(config("True"), {})).toBe(true);
    expect(signaturesChecked(config("on"), {})).toBe(true);
    expect(signaturesChecked(config("False"), {})).toBe(false);
    expect(signaturesChecked(config(), {})).toBe(false);
  });
  it("counts a signed page as proof, and knows nothing without the configuration", () => {
    expect(signaturesChecked(config(), { daemon_html_agent_class_c1: 2 })).toBe(true);
    expect(signaturesChecked(null, {})).toBeNull();
  });
});

describe("signatureNote", () => {
  it("says no agent counts as signed only on a per-host console; the whole-server console says what it read", () => {
    expect(signatureNote(false, false)).toBe(SIGNATURES_NOT_CHECKED);
    expect(signatureNote(false, true)).toBe(SIGNATURES_NOT_SEEN);
    expect(SIGNATURES_NOT_SEEN).not.toMatch(/not checked on this server/);
    // WebBotAuth is per server block: a per-host console speaks of its host, never the server.
    expect(SIGNATURES_NOT_CHECKED).toMatch(/on this host/);
    expect(SIGNATURES_NOT_CHECKED).not.toMatch(/server/);
    for (const isGlobal of [true, false]) {
      expect(signatureNote(true, isGlobal)).toBeNull();
      expect(signatureNote(null, isGlobal)).toBeNull();
    }
  });
});

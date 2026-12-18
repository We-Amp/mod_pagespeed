// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.

/**
 * Agent traffic: the HTML page responses the module counted by agent class
 * (`daemon_html_agent_class_c1`, `_c3`, `_c4`). Counting is on by default on
 * every server (AgentClassCounters) and needs no optimizer: each client
 * request whose response is an HTML page (a 200 of an HTML type) counts once.
 *
 * - c1: a signed or verified agent (nginx with WebBotAuth only);
 * - c3: a User-Agent that names a known AI agent;
 * - c4: everything else, browsers included.
 *
 * The three partition the counted pages, so their shares add up to 100%.
 * Missing counters (an older module, or counting off) and a total of 0 give
 * null: the card is not shown.
 */

import { TERMS } from "$lib/data/terms";

export type AgentTrafficKey = "signed" | "known" | "other";

export interface AgentTrafficRow {
  key: AgentTrafficKey;
  label: string;
  count: number;
  /** Share of all counted pages, 0..100. */
  percent: number;
}

export interface AgentTrafficView {
  total: number;
  rows: AgentTrafficRow[];
}

export const AGENT_TRAFFIC_VARIABLES: Record<AgentTrafficKey, string> = {
  signed: "daemon_html_agent_class_c1",
  known: "daemon_html_agent_class_c3",
  other: "daemon_html_agent_class_c4",
};

const LABELS: Record<AgentTrafficKey, string> = {
  signed: "Signed agents",
  known: TERMS.knownAiAgents,
  other: "Other (browsers and unknown)",
};

export const AGENT_TRAFFIC_NOTE =
  "HTML pages answered, counted once per request by the client's User-Agent (and a verified signature on nginx with Web Bot Auth). Turn counting off with AgentClassCounters off.";

export function agentTrafficView(vars: Record<string, number> | null | undefined): AgentTrafficView | null {
  if (!vars) return null;
  const keys: AgentTrafficKey[] = ["signed", "known", "other"];
  const counts = keys.map((key) => {
    const v = vars[AGENT_TRAFFIC_VARIABLES[key]];
    return typeof v === "number" && Number.isFinite(v) && v > 0 ? v : 0;
  });
  if (keys.every((key) => vars[AGENT_TRAFFIC_VARIABLES[key]] === undefined)) return null;
  const total = counts.reduce((a, b) => a + b, 0);
  if (total === 0) return null;
  return {
    total,
    rows: keys.map((key, i) => ({ key, label: LABELS[key], count: counts[i], percent: (counts[i] / total) * 100 })),
  };
}

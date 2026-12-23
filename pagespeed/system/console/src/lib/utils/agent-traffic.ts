// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.

/**
 * Agent traffic: the HTML page responses the module counted by agent class
 * (`daemon_html_agent_class_c1`, `_c3`, `_c4`). Counting is on by default on
 * every server (AgentClassCounters) and needs no optimizer: each client
 * request whose response is an HTML page (a 200 of an HTML type) counts once.
 *
 * - c1: a signed or verified agent (where the server checks Web Bot Auth
 *   signatures: nginx and Apache with WebBotAuth on);
 * - c3: a User-Agent that names a known AI agent;
 * - c4: everything else, browsers included.
 *
 * The three partition the counted pages, so their shares add up to 100%.
 * Missing counters (an older module, or counting off) and a total of 0 give
 * null: the card is not shown.
 */

import { TERMS } from "$lib/data/terms";
import { parseConfigText } from "./config-text";
import { formatCount, formatShare } from "./format";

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
  signed: "Signed AI agents",
  known: TERMS.knownAiAgents,
  other: "Other visitors",
};

/** The card's note; the option is set in mono (CopyText). */
export const AGENT_TRAFFIC_NOTE =
  "HTML pages by who asked. Agents are recognized by User-Agent, and where the server checks them by a verified Web Bot Auth signature. Turn off with `AgentClassCounters off`.";

/**
 * Said on a per-host console when its configuration checks no signatures, so
 * the signed row stays at zero. WebBotAuth is set per server block, so this
 * is said of the host, never of the server.
 */
export const SIGNATURES_NOT_CHECKED = "Signatures are not checked on this host, so no agent counts as signed here.";

/**
 * Said beside "none seen" when the signer card below lists verified
 * signers: the row counts HTML cache lookups since the web server started,
 * the card every verified request on the whole server, kept across restarts.
 */
export const SIGNED_CARD_COUNTS_APART =
  "This row counts HTML pages looked up since the web server started or reloaded; the Signed agents card below counts every verified request on the whole server.";

/**
 * The whole-server console reads the server-wide configuration only, and
 * WebBotAuth is set per server block: it says what it read, never that no
 * site checks signatures.
 */
export const SIGNATURES_NOT_SEEN = "No signed page has been counted yet. Signatures are checked only where WebBotAuth is on.";

/** The note under the card when no agent can count as signed as far as the console knows; null otherwise. */
export function signatureNote(checked: boolean | null, isGlobal: boolean): string | null {
  if (checked !== false) return null;
  return isGlobal ? SIGNATURES_NOT_SEEN : SIGNATURES_NOT_CHECKED;
}

/**
 * The HTML cache's lookups for agents (signed and known AI agents together):
 * daemon_html_lookup_served_agent and daemon_html_lookup_miss_agent. They
 * count the requests the agent class counters count, so they are all zero
 * when AgentClassCounters is off; the line is shown only once a lookup was
 * counted.
 */
export const AGENT_LOOKUP_VARIABLES = {
  served: "daemon_html_lookup_served_agent",
  miss: "daemon_html_lookup_miss_agent",
} as const;

const count = (vars: Record<string, number>, name: string): number => {
  const v = vars[name];
  return typeof v === "number" && Number.isFinite(v) && v > 0 ? v : 0;
};

/** "HTML cache hit rate for AI agents (signed or known by User-Agent): 57% of 14,109 pages looked up"; null before the first lookup. */
export function agentLookupLine(vars: Record<string, number> | null | undefined): string | null {
  if (!vars) return null;
  const served = count(vars, AGENT_LOOKUP_VARIABLES.served);
  const total = served + count(vars, AGENT_LOOKUP_VARIABLES.miss);
  if (total === 0) return null;
  return `HTML cache hit rate for AI agents (signed or known by User-Agent): ${formatShare((served / total) * 100)} of ${formatCount(total)} ${
    total === 1 ? "page" : "pages"
  } looked up`;
}

/**
 * Whether the server checks Web Bot Auth signatures, from the configuration
 * text (WebBotAuth on) and from a signed page already counted; null when
 * the configuration was not read.
 */
export function signaturesChecked(configText: string | null, vars: Record<string, number> | null | undefined): boolean | null {
  if (vars && count(vars, AGENT_TRAFFIC_VARIABLES.signed) > 0) return true;
  if (configText === null) return null;
  const value = parseConfigText(configText).options.WebBotAuth;
  return value !== undefined && /^(true|on|1)$/i.test(value.trim());
}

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

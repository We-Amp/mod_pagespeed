// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.

/**
 * Signed agents: the module's Web Bot Auth counter broken down by signer
 * (the admin page `web_bot_auth_signers`). Every verified request is counted
 * under the signer whose key verified it; a signed request whose key no
 * configured directory holds is an unknown signer, kept by the host it
 * claims.
 *
 * Two forms of the answer (`exact`):
 * - exact (the whole-server console where admin access is restricted):
 *   counts are numbers, every verified signer is a row with its keyid, and
 *   unknown signers are listed by claimed host;
 * - approximate (a public or per-host console): counts are coarse tiers
 *   ("1-99", "1k-10k", ...), only signers the server's configuration names
 *   are rows (the rest are counted under other signers), and no claimed
 *   host is listed.
 *
 * Every text field is operator- or requester-supplied: the page renders them
 * as text, never as markup.
 */

import { formatCount } from "./format";

export interface SignerRowResponse {
  signer?: unknown;
  name?: unknown;
  directory?: unknown;
  key?: unknown;
  count?: unknown;
}

export interface ClaimedHostResponse {
  claimed_host?: unknown;
  count?: unknown;
}

export interface SignerBreakdownResponse {
  counting?: unknown;
  exact?: unknown;
  scope?: unknown;
  /** The day the counter file started counting ("YYYY-MM-DD", UTC), where the module sends it. */
  since?: unknown;
  verified_total?: unknown;
  signers?: unknown;
  other_verified?: unknown;
  unknown_signer_total?: unknown;
  unknown_signers?: unknown;
  unknown_signer_other_hosts?: unknown;
  unknown_signer_no_claimed_host?: unknown;
}

/** A count as the answer gives it: a number (exact) or a tier (approximate). */
export interface SignerCount {
  /** For ordering: the number, or the tier's lower bound. */
  rank: number;
  text: string;
  zero: boolean;
}

export interface SignerRow {
  label: string;
  /** The key directory, when it is not already the label. */
  directory: string | null;
  /** The keyid (exact form only), when it is not already the label. */
  key: string | null;
  count: SignerCount;
}

export interface ClaimedHostRow {
  host: string;
  count: SignerCount;
}

export type SignerBreakdownView =
  | { counting: false }
  | {
      counting: true;
      exact: boolean;
      /** The day counting started ("YYYY-MM-DD"), or null when the answer does not say. */
      since: string | null;
      /** The counts are the whole server's (the module's `scope: "server"`). */
      wholeServer: boolean;
      verified: SignerCount;
      rows: SignerRow[];
      /** Verified requests of signers not listed; null when none. */
      other: SignerCount | null;
      unknown: SignerCount;
      /** Exact form only: unknown signers by the host they claim. */
      claimedHosts: ClaimedHostRow[];
      otherHosts: SignerCount | null;
      noClaimedHost: SignerCount | null;
    };

export const SIGNERS_TEXT = {
  heading: "Signed agents",
  exact: "Exact",
  approximate: "Approximate (public console)",
  approximatePerHost: "Approximate (per-host console)",
  lead: "Requests whose Web Bot Auth signature verified, by the signer whose key verified it.",
  // The counter is a file: its counts are kept across web server restarts and reloads.
  since: (day: string) => `Counted since ${day}, across web server restarts.`,
  noSince: "Counted over time; kept across web server restarts.",
  wholeServer: "Counts are for the whole server.",
  approximateNote:
    "Counts are ranges, and only signers this server's configuration names are listed; exact counts and keys show on a console where admin access is restricted.",
  notCounting: "Signers are not counted on this server.",
  empty: "No signed request has been counted yet.",
  signer: "Signer",
  directory: "Key directory",
  requests: "Requests",
  other: "Other signers",
  total: "All verified",
  unknown: "Signed with a key no configured key source holds",
  claimedHeading: "Unknown signers, by the host they claim",
  claimedHost: "Claimed host",
  otherHosts: "Other hosts",
  noClaimedHost: "No host claimed",
  overviewLink: "Signed agents by signer",
} as const;

const TIER_FLOOR: Record<string, number> = {
  "0": 0,
  "1-99": 1,
  "100-999": 100,
  "1k-10k": 1_000,
  "10k-100k": 10_000,
  "100k-1M": 100_000,
  "1M+": 1_000_000,
};

/** A count field: a finite number, or a tier string; null when absent or malformed. */
export function signerCount(value: unknown): SignerCount | null {
  if (typeof value === "number" && Number.isFinite(value) && value >= 0) {
    return { rank: value, text: formatCount(value), zero: value === 0 };
  }
  if (typeof value === "string" && value !== "") {
    const floor = TIER_FLOOR[value];
    // A tier this console does not know still reads as the server wrote it.
    return { rank: floor ?? 0, text: value === "0" ? "0" : value.replace("-", "–"), zero: value === "0" };
  }
  return null;
}

const text = (v: unknown): string => (typeof v === "string" ? v : "");

function byCount<T extends { count: SignerCount }>(rows: T[], label: (r: T) => string): T[] {
  return rows.sort((a, b) => b.count.rank - a.count.rank || label(a).localeCompare(label(b)));
}

/** The card's view of the answer; null for an answer that is not one. */
export function signerBreakdownView(response: SignerBreakdownResponse | null | undefined): SignerBreakdownView | null {
  if (!response || typeof response !== "object") return null;
  if (response.counting === false) return { counting: false };
  if (response.counting !== true) return null;
  const exact = response.exact === true;
  const zero = signerCount(0) as SignerCount;
  const rows: SignerRow[] = [];
  if (Array.isArray(response.signers)) {
    for (const raw of response.signers as SignerRowResponse[]) {
      if (!raw || typeof raw !== "object") continue;
      const label = text(raw.signer);
      const count = signerCount(raw.count);
      if (label === "" || count === null) continue;
      const directory = text(raw.directory);
      const key = exact ? text(raw.key) : "";
      rows.push({
        label,
        directory: directory !== "" && directory !== label ? directory : null,
        key: key !== "" && key !== label ? key : null,
        count,
      });
    }
  }
  const other = signerCount(response.other_verified);
  const claimedHosts: ClaimedHostRow[] = [];
  if (exact && Array.isArray(response.unknown_signers)) {
    for (const raw of response.unknown_signers as ClaimedHostResponse[]) {
      if (!raw || typeof raw !== "object") continue;
      const host = text(raw.claimed_host);
      const count = signerCount(raw.count);
      if (host === "" || count === null) continue;
      claimedHosts.push({ host, count });
    }
  }
  const nonZero = (c: SignerCount | null): SignerCount | null => (c === null || c.zero ? null : c);
  return {
    counting: true,
    exact,
    since: typeof response.since === "string" && /^\d{4}-\d{2}-\d{2}$/.test(response.since) ? response.since : null,
    wholeServer: response.scope === "server",
    verified: signerCount(response.verified_total) ?? zero,
    rows: byCount(rows, (r) => r.label),
    other: nonZero(other),
    unknown: signerCount(response.unknown_signer_total) ?? zero,
    claimedHosts: byCount(claimedHosts, (r) => r.host),
    otherHosts: exact ? nonZero(signerCount(response.unknown_signer_other_hosts)) : null,
    noClaimedHost: exact ? nonZero(signerCount(response.unknown_signer_no_claimed_host)) : null,
  };
}

/** Whether the view has anything to list (a signer, other signers, or an unknown signer). */
export function signersSeen(view: SignerBreakdownView | null): boolean {
  if (view === null || !view.counting) return false;
  return view.rows.length > 0 || view.other !== null || !view.verified.zero || !view.unknown.zero;
}

/**
 * The header label: exact, or approximate and why. The module answers coarse
 * on a per-host console, and on the whole-server console only when admin
 * access is public, so the console's own scope says which.
 */
export function signerPrecisionLabel(exact: boolean, wholeServerConsole: boolean): string {
  if (exact) return SIGNERS_TEXT.exact;
  return wholeServerConsole ? SIGNERS_TEXT.approximate : SIGNERS_TEXT.approximatePerHost;
}

/**
 * The card's lead: what is counted, over which window, and, on a per-host
 * console, that the counts are the whole server's. Never "since the web
 * server started": the counts outlive a restart.
 */
export function signerLead(view: SignerBreakdownView, wholeServerConsole: boolean): string {
  if (!view.counting) return "";
  const window = view.since !== null ? SIGNERS_TEXT.since(view.since) : SIGNERS_TEXT.noSince;
  const whose = !wholeServerConsole && view.wholeServer ? ` ${SIGNERS_TEXT.wholeServer}` : "";
  return `${SIGNERS_TEXT.lead} ${window}${whose}`;
}

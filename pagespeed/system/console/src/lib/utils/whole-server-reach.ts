// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.

/**
 * Whether the whole-server console next to a per-host console can be
 * opened from here. A web server may expose the per-host console to
 * visitors and refuse them the whole-server one (a 403 for the whole
 * location), so a link to it would lead to an error page. One HEAD request
 * for the whole-server console's configuration leaf per tab settles it,
 * sent without credentials (so a password prompt never appears) and without
 * following a redirect (a redirect to another site is not read, and is not
 * a refusal):
 *
 * - 403, or 401 without a WWW-Authenticate challenge: refused, the links
 *   are hidden;
 * - anything else (a success, a redirect, a 401 that asks for a password,
 *   a 404, a network error): unknown, the links stay as before.
 *
 * The module's own refusal of the global admin path does not show here: it
 * lets such a request fall through to the site, which answers 404 or 200,
 * so a link may still lead nowhere on such a server. The record lives in
 * lib/whole-server-reach.svelte.ts.
 */

import { globalConsoleHref } from "./urls-api";

export type Reach = "unknown" | "open" | "closed";

/** What the probe's answer needs: its status (0 for an unfollowed redirect) and whether it asks for credentials. */
export interface ReachAnswer {
  status: number;
  challenged: boolean;
}

/** What a probe's answer says; null: no HTTP answer (a network error). */
export function reachFromAnswer(answer: ReachAnswer | null): Reach {
  if (answer === null || answer.status === 0) return "unknown";
  if (answer.status >= 200 && answer.status < 300) return "open";
  if (answer.status === 403) return "closed";
  if (answer.status === 401 && !answer.challenged) return "closed";
  return "unknown";
}

export type ReachFetch = (input: string, init: RequestInit) => Promise<{ status: number; headers: { has(name: string): boolean } }>;

/** The probe's address, or null where there is nothing to probe (a whole-server console, a renamed admin path). */
export function reachProbeUrl(basePath: string): string | null {
  const base = globalConsoleHref(basePath, "");
  return base === null ? null : `${base}config`;
}

/** The probe's request: a HEAD, no credentials, no redirect followed. */
export const REACH_PROBE_INIT: RequestInit = { method: "HEAD", credentials: "omit", redirect: "manual", cache: "no-store" };

/** Probe once; a failed read is "unknown". */
export function probeReach(url: string, fetchFn: ReachFetch): Promise<Reach> {
  return fetchFn(url, REACH_PROBE_INIT).then(
    (r) => reachFromAnswer({ status: r.status, challenged: r.headers.has("WWW-Authenticate") }),
    () => "unknown" as const,
  );
}

/** `href` unless the whole-server console is known to refuse visitors here. */
export function openHref(href: string | null, reach: Reach): string | null {
  return reach === "closed" ? null : href;
}

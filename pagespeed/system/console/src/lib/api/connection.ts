// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.

import { unavailable } from "./unavailable";

/**
 * Whether the console can reach the server at all. Fed by AdminApiClient on
 * every request; read by the reconnect banner and the top bar. The daemon
 * proxy's own failure codes are panel states (the optimizer is down, the
 * server is not), so they never count here.
 */

export type ConnectionStatus = "connected" | "reconnecting";

export interface ConnectionView {
  status: ConnectionStatus;
  /** Consecutive requests without an answer from the server. */
  failures: number;
  /** Epoch ms of the last request the server answered; null before the first. */
  lastAnsweredAt: number | null;
  /**
   * The followed module reads whose last request got no answer
   * ("statistics"); empty when they answered. While the server answers
   * other reads, the top bar says it is partly connected.
   */
  notAnswering: readonly string[];
}

/**
 * The module reads the top bar follows one by one: the statistics, which
 * every data page polls, so a later answer clears them. A read made once
 * (the configuration) is left out: one failure would stick.
 */
const FOLLOWED_LEAVES: Readonly<Record<string, string>> = { stats_json: "statistics" };

/** The followed read a request path is, in the top bar's words; null for any other. */
export function moduleLeafName(path: string): string | null {
  if (path.includes("/v1/daemon/")) return null;
  const leaf = path.split("?")[0].split("/").filter((p) => p !== "").pop() ?? "";
  return FOLLOWED_LEAVES[leaf] ?? null;
}

/** The top bar's word for a partly answering server: "Partly connected: statistics not answering". */
export function partlyConnectedText(notAnswering: readonly string[]): string {
  return `Partly connected: ${notAnswering.join(", ")} not answering`;
}

/** A request that got no HTTP answer (the server or the network is down). */
export class NetworkError extends Error {
  constructor() {
    super("cannot reach the server");
    this.name = "NetworkError";
    Object.setPrototypeOf(this, NetworkError.prototype);
  }
}

/**
 * `status` null: no answer at all. A 502/503/504 on a module leaf comes from
 * a gateway in front of the module; on a v1/daemon leaf it is the proxy
 * describing the optimizer.
 */
export function isConnectionFailure(path: string, status: number | null): boolean {
  if (status === null) return true;
  if (path.startsWith("/v1/daemon/")) return false;
  return status === 502 || status === 503 || status === 504;
}

/** The proxy's own reason codes for a `/v1/daemon/` leaf's error body. */
const DAEMON_REASON_CODES = new Set([
  "daemon_unreachable",
  "daemon_not_configured",
  "endpoint_unsupported_by_daemon",
  "response_too_large",
]);

/**
 * The proxy's reason code from a `/v1/daemon/` error body, or null when the
 * body does not carry one -- e.g. a gateway in front of the whole server
 * answering for every leaf, module and daemon alike, with a body of its own.
 */
function daemonReasonCode(body: string | undefined): string | null {
  if (body === undefined) return null;
  try {
    const stripped = body.replace(/^\)\]\}'?\s*\n/, "");
    const parsed = JSON.parse(stripped) as { error?: unknown };
    return typeof parsed.error === "string" && DAEMON_REASON_CODES.has(parsed.error) ? parsed.error : null;
  } catch {
    return null;
  }
}

/**
 * Whether this server has an optimizer, as far as the console has seen:
 * any answer from a `/v1/daemon/` leaf says yes, the proxy's own
 * `daemon_not_configured` says no; until either, unknown. Read by the
 * sidebar, which mutes the optimizer's pages on a server without one.
 */
export type OptimizerPresence = "unknown" | "none" | "present";

export class OptimizerPresenceMonitor {
  private current: OptimizerPresence = "unknown";
  private readonly listeners = new Set<(p: OptimizerPresence) => void>();

  record(path: string, status: number | null, body?: string): void {
    if (status === null || !path.startsWith("/v1/daemon/")) return;
    let next = this.current;
    const code = daemonReasonCode(body);
    // An answer, or the proxy naming a configured optimizer that did not
    // answer: there is one. Only the proxy's own "not configured" says none.
    if ((status >= 200 && status < 300) || (code !== null && code !== "daemon_not_configured")) next = "present";
    else if (status === 503 && code === "daemon_not_configured") next = "none";
    if (next === this.current) return;
    this.current = next;
    for (const fn of this.listeners) fn(next);
  }

  /** Calls `fn` with the current state at once, then on every change. */
  subscribe(fn: (p: OptimizerPresence) => void): () => void {
    this.listeners.add(fn);
    fn(this.current);
    return () => {
      this.listeners.delete(fn);
    };
  }

  /** Back to unknown, without telling listeners (tests; a fresh console starts there). */
  reset(): void {
    this.current = "unknown";
  }
}

export const optimizerPresence = new OptimizerPresenceMonitor();

/** How recent another read's answer must be for a followed read's miss to read as "partly connected". */
export const PARTLY_HOLD_MS = 30_000;

const INITIAL: ConnectionView = { status: "connected", failures: 0, lastAnsweredAt: null, notAnswering: [] };

export class ConnectionMonitor {
  private current: ConnectionView = INITIAL;
  private readonly listeners = new Set<(v: ConnectionView) => void>();
  private waiters: Array<() => void> = [];
  /** When each followed read began getting no answer (a server error is an answer); cleared by its next answer. */
  private readonly followedFailedAt = new Map<string, number>();

  get view(): ConnectionView {
    return this.current;
  }

  /**
   * `body` is the leaf's own response body (when read). A 5xx on a
   * `/v1/daemon/` leaf whose body does not name one of the proxy's reason
   * codes is neutral: it is a gateway in front of the whole server, not the
   * module's own proxy describing the optimizer, so it is neither a failure
   * nor an answer -- recording either would flicker the banner and the top
   * bar on every sample of an outage that a gateway is fronting.
   */
  record(path: string, status: number | null, now: number, body?: string): void {
    optimizerPresence.record(path, status, body);
    const prev = this.current;
    if (status !== null && status >= 500 && status <= 599 && path.startsWith("/v1/daemon/") && daemonReasonCode(body) === null) {
      return;
    }
    // Which module reads go unanswered: each leaf's own last outcome.
    const leaf = moduleLeafName(path);
    const failed = isConnectionFailure(path, status);
    // A followed read that keeps getting no answer while another read has
    // answered since it began, and lately: the server is up and only this
    // read is not answering. The bar holds "partly connected" instead of
    // flipping to "not connected" and back on every poll (a retry included).
    // Once nothing else has answered for PARTLY_HOLD_MS, it is not connected.
    let partly = false;
    if (leaf !== null && failed) {
      const since = this.followedFailedAt.get(leaf);
      partly =
        since !== undefined && prev.lastAnsweredAt !== null && prev.lastAnsweredAt > since && now - prev.lastAnsweredAt <= PARTLY_HOLD_MS;
      if (since === undefined) this.followedFailedAt.set(leaf, now);
    } else if (leaf !== null) {
      this.followedFailedAt.delete(leaf);
    }
    let notAnswering = prev.notAnswering;
    // A followed read fails on no answer or a server error (a 500 is the server answering, without the figures).
    const leafFailed = status === null || status >= 500;
    if (leaf !== null && leafFailed && !notAnswering.includes(leaf)) notAnswering = [...notAnswering, leaf];
    if (leaf !== null && !leafFailed && notAnswering.includes(leaf)) notAnswering = notAnswering.filter((n) => n !== leaf);
    if (partly) {
      this.current = { ...prev, notAnswering };
    } else if (failed) {
      this.current = { ...prev, status: "reconnecting", failures: prev.failures + 1, notAnswering };
    } else {
      this.current = { status: "connected", failures: 0, lastAnsweredAt: now, notAnswering };
    }
    const waiters = this.waiters;
    this.waiters = [];
    for (const fn of waiters) fn();
    // The server is back: what it refused before may have been fixed.
    if (prev.status === "reconnecting" && this.current.status === "connected") unavailable.reset();
    if (
      this.current.status !== prev.status ||
      this.current.failures !== prev.failures ||
      this.current.notAnswering !== prev.notAnswering
    ) {
      for (const fn of this.listeners) fn(this.current);
    }
  }

  /** Resolves when the next request that counts settles: an answer, or none. */
  next(): Promise<void> {
    return new Promise((resolve) => this.waiters.push(resolve));
  }

  /** Calls `fn` with the current view at once, then on every status or failure-count change. */
  subscribe(fn: (v: ConnectionView) => void): () => void {
    this.listeners.add(fn);
    fn(this.current);
    return () => {
      this.listeners.delete(fn);
    };
  }

  reset(): void {
    this.current = INITIAL;
    this.followedFailedAt.clear();
  }
}

export const connection = new ConnectionMonitor();

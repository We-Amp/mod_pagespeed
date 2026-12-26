// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.

import type {
  StatsResponse,
  ConfigResponse,
  HistogramsResponse,
  CacheEntryResponse,
  CacheStructureResponse,
  PhysicalCachesResponse,
  PurgeResponse,
  HtmlCacheBreakerResponse,
  HtmlCacheRearmResponse,
  RawPurgeSetResponse,
  SavingsByHostResponse,
  PurgeSetResponse,
  ConsoleResponse,
  MessagesResponse,
  GroupedMessagesResponse,
  DaemonHealthResponse,
  DaemonStatsResponse,
  DaemonCooldownsResponse,
  CacheEntryKey,
  DaemonCacheUrlsResponse,
  DaemonAlternatesResponse,
  DaemonLogsResponse,
  TimeRangeParams,
  RulePacksResponse,
} from "./types";

import { parsePurgeSet } from "$lib/utils/purge";
import type { SignerBreakdownResponse } from "$lib/utils/web-bot-auth-signers";
import { MESSAGE_WINDOW_SECONDS } from "$lib/utils/message-groups";
import { NetworkError, connection } from "./connection";
import { UNAVAILABLE_STATUSES, leafKey, rememberable, unavailable } from "./unavailable";

// Identical GETs in flight at the same time share one request, whichever
// page or client instance asked: the daemon proxy serves one read per
// endpoint at a time, so two pages of one tab must not compete for it.
// The shared answer is one object handed to every caller: callers treat it
// as read-only (none mutates it today).
const inflight = new Map<string, Promise<unknown>>();

/**
 * The leaves the console's findings reuse when a page has just read them,
 * instead of asking again. Only these are recorded, so the record stays the
 * same size however long a page that reads a new URL on every poll is open.
 */
const REUSED_LEAVES = new Set([
  "/stats_json",
  "/v1/daemon/health",
  "/v1/daemon/stats",
  "/html_cache_breaker",
  `/message_history?${new URLSearchParams({ grouped: "1", window_s: String(MESSAGE_WINDOW_SECONDS) }).toString()}`,
]);

/**
 * When each reused leaf last answered, and with what (one record per URL;
 * an HTTP error answer is an answer too; no answer at all stamps nothing).
 */
const answered = new Map<string, { at: number; data?: unknown; error?: ApiError }>();

/**
 * A statistics answer with its timed counters among its `variables`. The
 * whole-server answer has them in both places; a per-host one has them only
 * in `timed_variables`, and every reader looks in `variables`.
 */
function withTimedVariables<T>(answer: T): T {
  const isMap = (v: unknown): v is Record<string, unknown> => v !== null && typeof v === "object" && !Array.isArray(v);
  if (!isMap(answer) || !isMap(answer.variables) || !isMap(answer.timed_variables)) return answer;
  return { ...answer, variables: { ...answer.timed_variables, ...answer.variables } };
}

/** The latest statistics-history answer, one slot per admin path. */
const latestHistory = new Map<string, unknown>();

/** How many answers are recorded (for tests: the record is bounded). */
export function recordedAnswers(): number {
  return answered.size + latestHistory.size;
}

/** Set in this browser session once any page has read the statistics history. */
export const HISTORY_READ_MARK = "pagespeed-console-history-read";

function markHistoryRead(): void {
  try {
    sessionStorage.setItem(HISTORY_READ_MARK, "1");
  } catch {
    // No session storage: the mark is simply absent.
  }
}

/** Every request is aborted after this long and reported as "no answer". */
export const REQUEST_TIMEOUT_MS = 15_000;

export class ApiError extends Error {
  status: number;
  /** What refused a purge, where the answer says (its JSON `kind` field: "whole"). */
  kind: string | null = null;
  /** The module's code for the refusal (its JSON `reason` field), when it gave one. */
  readonly reason: string | undefined;
  constructor(status: number, statusText: string, reason?: string) {
    super(`HTTP ${status}: ${statusText}`);
    this.status = status;
    this.reason = reason;
    Object.setPrototypeOf(this, ApiError.prototype);
  }
}

/**
 * A read of a leaf the server has turned off: refused with 401/403/410 (or
 * 404 on a module leaf) by whoever fronts or configures the console. Not a
 * network failure and not a server error: the view is off on purpose, the
 * pages show an explanation, and nothing asks again. A subclass of ApiError,
 * so code that looks at `status` keeps working.
 */
export class UnavailableError extends ApiError {
  readonly leaf: string;
  constructor(status: number, statusText: string, leaf: string) {
    super(status, statusText);
    this.leaf = leaf;
    this.name = "UnavailableError";
    Object.setPrototypeOf(this, UnavailableError.prototype);
  }
}

/** Whether `error` is a read of a leaf the server has turned off. */
export function isUnavailable(error: unknown): error is UnavailableError {
  return error instanceof UnavailableError;
}

/**
 * Whether a refusal of `path` with `status` and body `text` is "turned off".
 * The module's own refusals carry a JSON reason code (whole_server_console_only,
 * the daemon proxy's codes, "Unknown admin page"): those keep their specific
 * explanations. A 404 on a daemon leaf stays a plain ApiError too: it already
 * means "this module build lacks the leaf" and has its own explanation.
 */
function isTurnedOff(path: string, status: number, text: string): boolean {
  if (!UNAVAILABLE_STATUSES.has(status)) return false;
  if (status === 404 && path.startsWith("/v1/daemon/")) return false;
  try {
    const body = JSON.parse(text.replace(/^\)\]\}'?\s*\n/, "")) as { error?: unknown };
    // The module's codes are strings; the optimizer's own answer (passed
    // through by the daemon proxy) is an object.
    if (typeof body.error === "string" && body.error) return false;
    if (body.error !== null && typeof body.error === "object") return false;
  } catch {
    // Not JSON: a refusal from a proxy or the web server.
  }
  return true;
}

export class AdminApiClient {
  /** The admin path the console is served under, without a trailing slash. */
  readonly basePath: string;

  constructor(basePath: string) {
    this.basePath = basePath.replace(/\/$/, "");
  }

  private get<T>(path: string): Promise<T> {
    const url = `${this.basePath}${path}`;
    const off = unavailable.statusOf(leafKey(path));
    if (off !== undefined) {
      // Refused before: do not ask again.
      return Promise.reject(new UnavailableError(off, "turned off", leafKey(path)));
    }
    const shared = inflight.get(url);
    if (shared !== undefined) return shared as Promise<T>;
    const request = this.send<T>(path, url)
      .then(
        (answer) => {
          const data = path === "/stats_json" ? withTimedVariables(answer) : answer;
          if (REUSED_LEAVES.has(path)) answered.set(url, { at: Date.now(), data });
          else if (path.startsWith("/graphs?")) latestHistory.set(this.basePath, data);
          return data;
        },
        (error: unknown) => {
          if (error instanceof ApiError && REUSED_LEAVES.has(path)) answered.set(url, { at: Date.now(), error });
          throw error;
        },
      )
      .finally(() => {
        inflight.delete(url);
      });
    inflight.set(url, request);
    return request;
  }

  /**
   * The answer `path` last gave, when it answered within `maxAgeMs`: its
   * body, or its error answer; undefined when it was never answered or
   * answered earlier.
   */
  recentReply<T>(path: string, maxAgeMs: number, now: number = Date.now()): { data: T } | { error: ApiError } | undefined {
    const hit = answered.get(`${this.basePath}${path}`);
    if (hit === undefined || now - hit.at > maxAgeMs) return undefined;
    return hit.error !== undefined ? { error: hit.error } : { data: hit.data as T };
  }

  /** The latest answer of any statistics-history read in this tab, or undefined. */
  latestHistoryAnswer(): ConsoleResponse | undefined {
    return latestHistory.get(this.basePath) as ConsoleResponse | undefined;
  }

  private async send<T>(path: string, url: string, init?: RequestInit): Promise<T> {
    let response: Response;
    // A request that never answers (a black-holed connection, or one whose
    // headers arrive but whose body then stalls) must not stall the poller
    // waiting on it: abort it and report "no answer". The timer is cleared
    // only once the body has been consumed, on every path below, so a
    // stalled body is covered exactly like a stalled connect.
    const abort = new AbortController();
    const timer = setTimeout(() => abort.abort(), REQUEST_TIMEOUT_MS);
    try {
      response = await fetch(url, { ...init, signal: abort.signal });
    } catch {
      clearTimeout(timer);
      connection.record(path, null, Date.now());
      throw new NetworkError();
    }
    let text: string;
    try {
      // Always try JSON first — the backend may serve JSON with a wrong
      // content-type (e.g. application/javascript instead of application/json).
      text = await response.text();
    } catch {
      clearTimeout(timer);
      connection.record(path, null, Date.now());
      throw new NetworkError();
    }
    clearTimeout(timer);
    connection.record(path, response.status, Date.now(), text);
    if (!response.ok) {
      if (init === undefined && isTurnedOff(path, response.status, text)) {
        const key = leafKey(path);
        // A 404, or a refusal of a leaf that answers for one entry, may be
        // about that entry alone; only a refusal of the leaf itself is
        // remembered.
        if (response.status !== 404 && rememberable(path)) unavailable.mark(key, response.status);
        throw new UnavailableError(response.status, response.statusText, key);
      }
      throw this.errorFromBody(response.status, response.statusText, text);
    }
    return this.parseResponse<T>(response.status, text);
  }

  private post<T>(
    path: string,
    body?: Record<string, unknown>,
  ): Promise<T> {
    return this.send<T>(path, `${this.basePath}${path}`, {
      method: "POST",
      headers: body
        ? { "Content-Type": "application/json", "X-Requested-With": "XMLHttpRequest" }
        : { "X-Requested-With": "XMLHttpRequest" },
      body: body ? JSON.stringify(body) : undefined,
    });
  }

  /**
   * Build an ApiError from a non-2xx response's already-read body, preferring
   * the backend's JSON `error` field over the bare status text. Admin
   * handlers put the actionable message in the body (e.g. "console_logger
   * must be enabled to use '?json'", CSRF/rate-limit reasons, "Unknown admin
   * page"), so surfacing it turns "HTTP 404" into a fix.
   */
  private errorFromBody(status: number, statusText: string, text: string): ApiError {
    let detail = statusText;
    let reason: string | undefined;
    let kind: string | null = null;
    try {
      const stripped = text.replace(/^\)\]\}'?\s*\n/, "");
      const body = JSON.parse(stripped) as { error?: unknown; reason?: unknown; kind?: unknown };
      if (typeof body.error === "string" && body.error) detail = body.error;
      if (typeof body.reason === "string" && body.reason) reason = body.reason;
      if (typeof body.kind === "string") kind = body.kind;
    } catch {
      // Non-JSON or unreadable body: keep the status text.
    }
    const error = new ApiError(status, detail, reason);
    error.kind = kind;
    return error;
  }

  /**
   * Parse a response body as JSON, stripping any XSSI protection prefix
   * (e.g. ")]}'\n" or ")]}\n") that some endpoints prepend.
   */
  private parseResponse<T>(status: number, text: string): T {
    // Strip XSSI protection prefix if present.
    const stripped = text.replace(/^\)\]\}'?\s*\n/, "");
    try {
      return JSON.parse(stripped) as T;
    } catch {
      throw new ApiError(status, `Invalid JSON response: ${text.substring(0, 200)}`);
    }
  }

  // ── Statistics ──────────────────────────────────────────────

  async getStats(): Promise<StatsResponse> {
    return this.get<StatsResponse>("/stats_json");
  }

  // ── Configuration ──────────────────────────────────────────

  async getConfig(): Promise<ConfigResponse> {
    return this.get<ConfigResponse>("/config");
  }

  // ── Histograms ─────────────────────────────────────────────

  /** Every histogram, or with `names` only those (one read; an unknown name is skipped). */
  async getHistograms(names?: readonly string[]): Promise<HistogramsResponse> {
    const query = names === undefined ? "" : `?names=${names.map(encodeURIComponent).join(",")}`;
    return this.get<HistogramsResponse>(`/histograms${query}`);
  }

  // ── Caches ─────────────────────────────────────────────────

  async getCacheStructure(): Promise<CacheStructureResponse> {
    return this.get<CacheStructureResponse>("/cache");
  }

  /** The module's cache lookup for a URL; `userAgent` asks as that client would. */
  async getCacheEntry(url: string, userAgent?: string): Promise<CacheEntryResponse> {
    const ua = userAgent ? `&user_agent=${encodeURIComponent(userAgent)}` : "";
    return this.get<CacheEntryResponse>(`/cache?url=${encodeURIComponent(url)}${ua}`);
  }

  async getPhysicalCaches(): Promise<PhysicalCachesResponse> {
    return this.get<PhysicalCachesResponse>("/cache?physical_caches");
  }

  async purgeUrl(url: string): Promise<PurgeResponse> {
    return this.post<PurgeResponse>(`/cache?purge=${encodeURIComponent(url)}`);
  }

  // ── HTML cache circuit breaker ─────────────────────────────

  async getHtmlCacheBreaker(): Promise<HtmlCacheBreakerResponse> {
    return this.get<HtmlCacheBreakerResponse>("/html_cache_breaker");
  }

  /** Compare-and-clear: refused when the record no longer holds this trip. */
  async rearmHtmlCacheBreaker(generation: string, tripTimeS: number): Promise<HtmlCacheRearmResponse> {
    return this.post<HtmlCacheRearmResponse>(
      `/html_cache_breaker?rearm=${encodeURIComponent(`${generation}:${tripTimeS}`)}`,
    );
  }

  /** The Web Bot Auth counter by signer (web-bot-auth-signers.ts); 404 on a module without the page. */
  async getWebBotAuthSigners(): Promise<SignerBreakdownResponse> {
    return this.get<SignerBreakdownResponse>("/web_bot_auth_signers");
  }

  /** The module's saving by virtual host (module-host-savings.ts); 404 on a module without the page. */
  async getSavingsByHost(): Promise<SavingsByHostResponse> {
    return this.get<SavingsByHostResponse>("/savings_by_host");
  }

  async getPurgeSet(): Promise<PurgeSetResponse> {
    const raw = await this.get<RawPurgeSetResponse>("/cache?purge_set");
    if (typeof raw.purge_set === "string") return parsePurgeSet(raw);
    // A module that predates the name answers with its cache listing: ask by the old name, which every module answers.
    return parsePurgeSet(await this.get<RawPurgeSetResponse>("/cache?new_set="));
  }

  // ── Console ────────────────────────────────────────────────

  async getConsole(params?: TimeRangeParams): Promise<ConsoleResponse> {
    const query = new URLSearchParams();
    // The backend requires "json" to return JSON instead of the SPA shell.
    query.set("json", "1");
    // Backend uses "start_time" / "end_time" / "granularity".
    if (params?.start !== undefined) query.set("start_time", String(params.start));
    if (params?.end !== undefined) query.set("end_time", String(params.end));
    if (params?.granularity_ms !== undefined)
      query.set("granularity", String(params.granularity_ms));
    const qs = query.toString();
    return this.get<ConsoleResponse>(`/console${qs ? `?${qs}` : ""}`);
  }

  // ── Rule packs ─────────────────────────────────────────────

  /** The Rule packs status as JSON; `pack` selects whose decision log the tail is read from. */
  async getRulePacks(pack?: string): Promise<RulePacksResponse> {
    const query = new URLSearchParams({ json: "1", limit: "1000" });
    if (pack) query.set("pack", pack);
    return this.get<RulePacksResponse>(`/rule_packs?${query.toString()}`);
  }

  // ── Messages ───────────────────────────────────────────────

  async getMessages(since?: number): Promise<MessagesResponse> {
    return this.get<MessagesResponse>(
      since === undefined ? "/message_history" : `/message_history?since=${since}`,
    );
  }

  /**
   * The message log grouped by message template, with each group's count
   * within the last `windowSeconds`. A module that predates the grouped mode
   * ignores both parameters and answers the plain list; toMessageDigest
   * tells the two apart by shape.
   */
  async getMessageGroups(windowSeconds: number): Promise<GroupedMessagesResponse | MessagesResponse> {
    const query = new URLSearchParams({ grouped: "1", window_s: String(Math.floor(windowSeconds)) });
    return this.get<GroupedMessagesResponse | MessagesResponse>(`/message_history?${query.toString()}`);
  }

  // ── Graphs ─────────────────────────────────────────────────

  /** `names` narrows the reply to those logged variables (the module reads at most 64). */
  async getGraphs(params?: TimeRangeParams, names?: readonly string[]): Promise<ConsoleResponse> {
    const query = new URLSearchParams();
    // The backend requires "json" to return JSON instead of the SPA shell.
    query.set("json", "1");
    if (names !== undefined && names.length > 0) query.set("var_titles", names.join(","));
    // Backend uses "start_time" / "end_time" / "granularity" (not "start"/"end"/"granularity_ms").
    if (params?.start !== undefined) query.set("start_time", String(params.start));
    if (params?.end !== undefined) query.set("end_time", String(params.end));
    if (params?.granularity_ms !== undefined)
      query.set("granularity", String(params.granularity_ms));
    const qs = query.toString();
    markHistoryRead();
    return this.get<ConsoleResponse>(`/graphs${qs ? `?${qs}` : ""}`);
  }

  // ── Daemon ─────────────────────────────────────────────────
  // Read-only proxy of the optimizer daemon's management API. A 502 means the
  // daemon is unreachable or not configured — a normal operating state the
  // panels render as an empty state, not an error.

  async daemonHealth(): Promise<DaemonHealthResponse> {
    return this.get<DaemonHealthResponse>("/v1/daemon/health");
  }

  async daemonStats(): Promise<DaemonStatsResponse> {
    return this.get<DaemonStatsResponse>("/v1/daemon/stats");
  }

  async daemonCooldowns(): Promise<DaemonCooldownsResponse> {
    return this.get<DaemonCooldownsResponse>("/v1/daemon/cooldowns");
  }

  // ── Daemon: cached-URL index ─────────────────────────────
  // Whole-server console only: the module answers 403
  // "whole_server_console_only" on a per-vhost console, and 404 without a
  // reason code on a module build that predates the leaves — both render
  // as explanations, not errors. An entry is named by path + host + scheme
  // (CacheEntryKey). cache/content serves image bytes and is addressed
  // through daemonCacheContentUrl() as an <img> src, never fetched into JS.

  async daemonCacheUrls(
    offset: number,
    limit: number,
    hostname?: string,
  ): Promise<DaemonCacheUrlsResponse> {
    const query = new URLSearchParams();
    if (offset > 0) query.set("offset", String(offset));
    query.set("limit", String(limit));
    // One host's URLs: the module's allow-listed, validated hostname
    // parameter, filtered by the optimizer itself.
    if (hostname !== undefined) query.set("hostname", hostname);
    return this.get<DaemonCacheUrlsResponse>(
      `/v1/daemon/cache/urls?${query.toString()}`,
    );
  }

  private entryQuery(entry: CacheEntryKey): URLSearchParams {
    const query = new URLSearchParams({
      url: entry.url,
      hostname: entry.host,
      scheme: entry.scheme,
    });
    if (entry.site !== undefined) query.set("site", entry.site);
    return query;
  }

  async daemonCacheAlternates(entry: CacheEntryKey): Promise<DaemonAlternatesResponse> {
    return this.get<DaemonAlternatesResponse>(
      `/v1/daemon/cache/alternates?${this.entryQuery(entry).toString()}`,
    );
  }

  /**
   * The URL of one variant's bytes, for use as an <img> src only: the bytes
   * pass the module's media-type gate (image/png|jpeg|gif|webp|avif behind
   * nosniff and a sandboxing CSP), so they are never fetched into JS.
   */
  daemonCacheContentUrl(entry: CacheEntryKey, alternateId: number): string {
    const query = this.entryQuery(entry);
    query.set("alternate_id", String(alternateId));
    return `${this.basePath}/v1/daemon/cache/content?${query.toString()}`;
  }

  /**
   * The HTTP status a HEAD for one variant's bytes gets — headers only, no
   * bytes read into JS. The preview queue uses it after an <img> failed to
   * tell "busy" (429, retry) from a permanent failure; 0 when no answer
   * arrives.
   */
  async daemonCacheContentStatus(entry: CacheEntryKey, alternateId: number): Promise<number> {
    try {
      const response = await fetch(this.daemonCacheContentUrl(entry, alternateId), {
        method: "HEAD",
        cache: "no-store",
      });
      return response.status;
    } catch {
      return 0;
    }
  }

  // ── Daemon: log ring ──────────────────────────────────────────
  // Whole-server console only: the module answers 403
  // "whole_server_console_only" on a per-vhost console, 404 on a module
  // without the leaf, 501 "endpoint_unsupported_by_daemon" on an optimizer
  // without the route, and 502 "response_too_large" for an answer over its
  // cap — all render as explanations, not raw errors.

  /**
   * A page of the optimizer log ring: at most 500 entries (the daemon's
   * maximum page, which it also bounds in bytes). `since` is the last
   * page's `next_since`, passed back verbatim; absent, the newest entries.
   */
  async daemonLogs(since?: number): Promise<DaemonLogsResponse> {
    const query = new URLSearchParams();
    if (since !== undefined) query.set("since", String(since));
    query.set("limit", "500");
    return this.get<DaemonLogsResponse>(`/v1/daemon/logs?${query.toString()}`);
  }
}

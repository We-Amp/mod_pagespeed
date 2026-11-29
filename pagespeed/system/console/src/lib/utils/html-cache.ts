// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.

/**
 * The HTML cache panel (DaemonHtmlCache report-only, serve-variants and
 * serve-cached-html), from the module's own counters. In report-only it says what the policy would
 * store and why it refuses the rest, and nothing is stored or served. In
 * serve-variants it also counts what was stored, removed and answered as
 * Markdown, and why a request fell through to the origin's page. In
 * serve-cached-html it also counts the stored pages answered, by the class of
 * the request, and the shadow sample of what the scope kept from the cache. A missing or
 * malformed counter reads as zero. The mode comes from the configuration (GET
 * /config); only when that cannot be read is it inferred from the counters.
 * Only counters are shown: no body, cookie, client address or user agent.
 *
 * All of this panel's wording lives in HTML_CACHE_TEXT.
 */

export const HTML_CACHE_TEXT = {
  heading: "HTML cache report",
  off: "Off. Set DaemonHtmlCache to report-only to see what the policy would store, or to serve-variants to store and serve Markdown.",
  unavailable:
    "Unavailable: the HTML cache is on, but no optimizer is configured, the optimizer library is older than the policy, or this server (IIS, Envoy) has no report yet.",
  waiting: "On. No HTML response has been evaluated yet.",
  intro: "Report only: nothing is stored or served because of these numbers.",
  introServe:
    "Serve variants: where this server, the optimizer library and the optimizer support it and AgentOptimize is on, pages the policy allows are stored and requests that prefer Markdown are answered from the stored copy. Whether that is happening shows in the counters below and in the list of reasons serving may be off; otherwise the numbers are the report.",
  inferred: "(inferred from the counters)",
  decisionLog: "Per-request decisions are in the decision log under LogDir/daemon-html on the server.",
  unavailableSince: "requests could not use serving since the server started",
  mode: "Mode",
  introCached:
    "Serve cached HTML: where this server, the optimizer library (C API 1.15 or newer) and the optimizer support it and AgentOptimize is on, a stored page the origin marked fresh is answered to the requests the scope admits, after the page's own rewriting, and Markdown preferences are answered as in serve-variants. Whether that is happening shows in the counters below.",
  modeNames: {
    off: "off",
    "report-only": "report-only",
    "serve-variants": "serve-variants",
    "serve-cached-html": "serve-cached-html",
  },
  modeUnknown: "unknown (configuration not readable)",
  stored: "Stored",
  storedNote: "Entries written and kept. No byte total or per-class split is counted.",
  removed: "Removed",
  removedOnRefusal: "Removed on refusal",
  purgeRaceRefused: "Store refused after a purge",
  restoreSkipped: "Re-stores skipped (unchanged)",
  notifySent: "Optimizer notifications sent",
  notifyLimited: "Notifications held back (rate limit)",
  markdownServed: "Markdown answers (200)",
  markdownNotModified: "Markdown answers (304)",
  markdownCodings: "Markdown 200s by coding",
  markdownBr: "brotli",
  markdownGzip: "gzip",
  markdownIdentity: "uncompressed",
  encodedCopies: "Compressed copies not sent",
  encodedMissing: "missing",
  encodedUnbound: "out of date",
  compressDemands: "asked of the optimizer",
  codedFallback: "Compressed copies sent uncompressed (a body filter of the server)",
  storeRefusals: "Store refusals by the engine",
  fallthroughs: "Fall-throughs to the origin page, by reason",
  htmlFallthroughs: "Fall-throughs on the stored entry and the page, by reason",
  degraded: "Serving is not active",
  degradedIntro:
    "The module is not serving, so it runs as report-only. Usually one of these holds; the server log names which one:",
  degradedHistory: "Serving was not active at some point since the server started. If you have since fixed the cause, this count stops growing. Possible causes:",
  degradedCauses: [
    "optimizer library below 1.14",
    "worker not in a markdown mode",
    "worker agent-optimize off",
    "the optimizer's shared cache is not open",
    "on Apache or IIS, optimizer library below 1.15 (binding each stored page to its target needs it)",
  ],
  variantsOnly: "Optimizer library below 1.15: no stored page is served",
  variantsOnlyIntro:
    "The mode is serve-cached-html but the optimizer library is older than C API 1.15, so no stored page is answered. On nginx the module still serves Markdown variants as in serve-variants; on Apache and IIS, which bind every stored page to its target, nothing is stored or served (report-only). Update the optimizer library to serve stored pages.",
  variantsOnlyHistory:
    "HTML responses or Markdown requests were seen with the optimizer library below 1.15 at some point since the server started: at most variants were served on nginx, and nothing on Apache and IIS. If you have since updated the library, this count stops growing.",
  settings: "Settings in force",
  settingScope: "Scope",
  settingScopeNote: {
    agents: "requests of known agents, and requests that prefer Markdown",
    all: "every request",
  },
  settingCap: "Longest a stored page is served",
  settingCapNone: "no cap (the origin's lifetime only)",
  settingCapDefault: "default",
  settingCredentialed: "Credentialed option",
  settingCredentialedNote: {
    "anonymous-only": "a request with a cookie is stored and served only when every cookie is on the ignore list",
    "explicit-public": "a request with a cookie is also stored and served for a page the origin marks public or s-maxage",
  },
  settingIgnoreList: "Built-in ignore list of analytics cookies",
  settingIgnoreOn: "on",
  settingIgnoreOff: "off",
  settingAdditions: "Cookie names added to the ignore list",
  settingNone: "none",
  settingUnknown: "unknown",
  settingsLibrary: "The credentialed option and the ignore list need optimizer C API 1.15; with an older library every cookie counts as a cookie.",
  served: "Stored pages served",
  servedByClass: "by class of request",
  classC1: "signed agents",
  classC3: "agent user-agent tokens",
  classPreference: "Markdown preference, no copy sent",
  classUnclassed: "other requests",
  agentRequests: "Agent HTML requests",
  hitShare: "Share served from the stored page",
  hitShareNote: "pages served to agents (signed, known by token, or preferring Markdown) of agent HTML requests",
  shadow: "Shadow sample (requests the scope kept from the cache)",
  shadowSampled: "Requests sampled",
  shadowWouldServe: "Would have been served under scope all",
  shadowWouldServeShare: "Would-serve share of the sample",
  shadowDiffers: "Of those, the origin then answered with another body",
  shadowReasons: "Would have fallen through, by reason",
  invalidated: "Unsafe-method invalidations",
  invalidatedNote: "Unsafe requests (POST, PUT, DELETE and similar) the origin answered without an error, which fenced the page they name and asked for its removal",
  freshBodyChanged: "Stored again with another body while still fresh",
  freshBodyChangedNote: "Information only: a sign of a page that varies in ways the policy did not see.",
  blockingCookies:
    "The name of the cookie that blocks a request is in the decision log: look for the lines with reason cookie_request; the detail field names the cookie. Cookie values are never recorded.",
  agentOptimizeOff: "With the module's AgentOptimize off, the module only reports and no counter shows it.",
  warnings: "Warnings",
  evaluated: "HTML responses evaluated",
  unavailableCount: "Not evaluated (unavailable)",
  wouldStore: "Would store",
  refused: "Refused",
  reasons: "Refusals by reason",
  reason: "Reason",
  count: "Responses",
} as const;

const REFUSED_PREFIX = "daemon_html_refused_";
const FALLTHROUGH_PREFIX = "daemon_markdown_fallthrough_";
const HTML_FALLTHROUGH_PREFIX = "daemon_html_fallthrough_";
const WOULD_FALLTHROUGH_PREFIX = "daemon_html_would_fallthrough_";

/** Counters that should stay at zero; each is shown as a warning when it moves. */
export const HTML_CACHE_WARNINGS: ReadonlyArray<readonly [string, string]> = [
  ["daemon_html_sidecar_unpaired_stale", "Stored copies whose saved headers did not pair with them were found stale."],
  ["daemon_html_epoch_write_failed", "A purge could not be recorded; the site's stored copies are treated as purged until it can."],
  ["daemon_html_purge_remove_failed", "A purged copy could not be removed from the cache."],
  ["daemon_html_refused_url_disagree", "The server and the module disagree about a request's URL, so nothing is stored for it."],
  ["daemon_html_hit_recorded", "A recording started for a request the stored page answered. Must stay at zero."],
  ["daemon_html_hit_forbidden_header", "A stored header block held a line a hit never carries (a cookie, a validator, a coding or a range); the hit was refused. Must stay at zero."],
  ["daemon_html_unexpected_validate", "A validation was asked for although the request ruled it out. Must stay at zero."],
  ["daemon_html_served_credentialed_refused", "A serve the credentialed policy forbids was refused at the last step. Must stay at zero."],
  ["daemon_html_would_serve_body_differs", "A page the shadow sample says scope all would have served was answered by the origin with another body while still fresh. Expected near zero on pages that do not vary within their lifetime; read it, next to the would-serve count, before widening the scope to all."],
  ["daemon_html_invalidate_failed", "A stored page could not be removed after an unsafe request."],
  ["daemon_html_serve_cached_html_unavailable", "HTML responses and Markdown requests while the optimizer library is below 1.15: serve-cached-html runs as serve-variants at most, and on Apache and IIS, which bind every stored page to its target, it runs report-only."],
  ["daemon_markdown_transport_conflict", "A Markdown answer still carried a Content-Encoding or Content-Range header (a compression or range filter ignored the module's no-compress mark). Must stay at zero. On Apache a stage that applies the compressed copy's own coding a second time is not detected."],
];

/** The wait after a failed read of /config, doubled for each further failure, up to the cap. */
export const CONFIG_RETRY_FIRST_MS = 10_000;
export const CONFIG_RETRY_MAX_MS = 5 * 60_000;

/** How long to wait before reading /config again after `failures` failed reads in a row. */
export function configRetryDelayMs(failures: number): number {
  return Math.min(CONFIG_RETRY_MAX_MS, CONFIG_RETRY_FIRST_MS * 2 ** Math.max(0, failures - 1));
}

export interface HtmlCacheReason {
  name: string;
  count: number;
}

export type HtmlCacheState = "off" | "waiting" | "unavailable" | "reporting";

/** The DaemonHtmlCache option as configured; null when the configuration could not be read. */
export type HtmlCacheMode = "off" | "report-only" | "serve-variants" | "serve-cached-html" | null;

/** True in the modes that store pages and answer from them. */
export function servesFromStore(mode: HtmlCacheMode): boolean {
  return mode === "serve-variants" || mode === "serve-cached-html";
}

/** The serve-cached-html settings in force, read from the configuration; defaults fill what is not listed. */
export interface HtmlCacheSettings {
  scope: string;
  /** Seconds; 0 means no cap; null when the value could not be read. */
  maxAgeS: number | null;
  credentialed: string;
  ignoreList: boolean | null;
  /** Cookie names (never values) added to the ignore list. */
  additions: string[];
}

export interface HtmlCacheWarning {
  name: string;
  count: number;
  text: string;
}

export interface HtmlCacheView {
  state: HtmlCacheState;
  evaluated: number;
  wouldStore: number;
  refused: number;
  unavailable: number;
  /** Would-store as a share of evaluated, 0 to 100; null with nothing evaluated. */
  wouldStorePercent: number | null;
  /** Largest first, ties by name; only reasons with a count. */
  reasons: HtmlCacheReason[];
  /** The configured mode; inferred from the counters when it could not be read. */
  mode: HtmlCacheMode;
  stored: number;
  removed: number;
  removedOnRefusal: number;
  purgeRaceRefused: number;
  restoreSkipped: number;
  notifySent: number;
  notifyLimited: number;
  markdownServed: number;
  markdownNotModified: number;
  /** Markdown 200s by the coding sent (C API 1.16 libraries only). */
  markdownServedBr: number;
  markdownServedGzip: number;
  markdownServedIdentity: number;
  /** Compressed copies a request preferred that were missing or out of date,
   * and the requests to the optimizer to write them. */
  encodedCopyMissing: number;
  encodedCopyUnbound: number;
  compressDemandSent: number;
  /** Compressed answers the server sent as the plain copy (a body filter). */
  codedFallback: number;
  /** Store refusals the engine counts itself (budget, URL disagreement, sidecar write). */
  storeRefusals: HtmlCacheReason[];
  /** Requests that fell through to the origin page, by reason; largest first. */
  fallthroughs: HtmlCacheReason[];
  /** True when the mode was inferred from the counters, not read from the configuration. */
  modeInferred: boolean;
  /** True in serve-variants while serving is blocked now: the counter rose since the previous sample. */
  servingBlocked: boolean;
  /** HTML responses that could not use serving since the server started. */
  servingUnavailableTotal: number;
  /** Warning counters that moved. */
  warnings: HtmlCacheWarning[];
  /** The settings in force (serve-variants and serve-cached-html); null when unread. */
  settings: HtmlCacheSettings | null;
  /** serve-cached-html: stored pages answered, and by the class of request. */
  servedHtml: number;
  servedHtmlC1: number;
  servedHtmlC3: number;
  servedHtmlMarkdownPreference: number;
  servedHtmlUnclassed: number;
  /** Agent-classed GET and HEAD HTML requests evaluated, served or not. */
  agentHtmlRequests: number;
  /** Stored pages served as a share of the agent HTML requests, 0 to 100; null with none. */
  hitSharePercent: number | null;
  /** The shadow sample: requests read, would-serve under scope all, and those whose origin body differed. */
  shadowSampled: number;
  wouldServeHtml: number;
  wouldServeBodyDiffers: number;
  wouldServePercent: number | null;
  /** The shadow sample's reasons a request would have fallen through, largest first. */
  wouldFallthroughs: HtmlCacheReason[];
  /** Fall-throughs of the stored-page answer and the entry's own record, largest first. */
  htmlFallthroughs: HtmlCacheReason[];
  invalidatedUnsafe: number;
  freshBodyChanged: number;
  /** serve-cached-html while the library is below 1.15: the counter rose since the previous sample. */
  variantsOnlyNow: boolean;
  /** HTML responses counted since start while the mode ran as serve-variants for that reason. */
  variantsOnlyTotal: number;
}

function count(stats: Record<string, unknown>, name: string): number {
  const value = stats[name];
  return typeof value === "number" && Number.isFinite(value) && value > 0 ? value : 0;
}

const MODE_LINE = /^\s*DaemonHtmlCache \(dhc\)\s+(\S+)\s*$/m;

/**
 * The mode from a GET /config answer: the scope's effective configuration, else
 * the server's. An option left at its default is not listed, which is off.
 */
export function htmlCacheMode(config: unknown): HtmlCacheMode {
  if (config === null || typeof config !== "object") return null;
  const c = config as { effective_config?: unknown; config?: unknown };
  const text =
    typeof c.effective_config === "string" && c.effective_config !== ""
      ? c.effective_config
      : typeof c.config === "string"
        ? c.config
        : null;
  if (text === null) return null;
  const value = text.match(MODE_LINE)?.[1];
  if (value === undefined || value === "off") return "off";
  // A value this console does not know (a newer server): the mode is unknown, not off.
  return value === "report-only" || value === "serve-variants" || value === "serve-cached-html" ? value : null;
}

function optionValue(text: string, shortName: string): string | null {
  const match = text.match(new RegExp(`^\\s*\\S+ \\(${shortName}\\)\\s+(.*?)\\s*$`, "m"));
  return match ? match[1] : null;
}

// An RFC 6265 cookie-name token, optionally ending in * (a prefix); also the other settings' words.
const SETTING_WORD = /^[A-Za-z0-9!#$%&'+^_`|~.*-]{1,64}$/;
const MAX_ADDITIONS = 64;

/**
 * The serve-cached-html settings from a GET /config answer, with the defaults
 * (agents, 3600 s, anonymous-only, ignore list on, no additions) for an option
 * not listed; null when the configuration could not be read.
 */
export function htmlCacheSettings(config: unknown): HtmlCacheSettings | null {
  if (config === null || typeof config !== "object") return null;
  const c = config as { effective_config?: unknown; config?: unknown };
  const text =
    typeof c.effective_config === "string" && c.effective_config !== ""
      ? c.effective_config
      : typeof c.config === "string"
        ? c.config
        : null;
  if (text === null) return null;
  const word = (short: string, fallback: string): string => {
    const v = optionValue(text, short);
    return v === null ? fallback : SETTING_WORD.test(v) ? v : "?";
  };
  const cap = optionValue(text, "dhcma");
  const ignore = word("dhcics", "on").toLowerCase();
  // Space separated; Envoy writes a comma list. Names the panel cannot show are left out of the list.
  const additions = [
    ...new Set((optionValue(text, "dhcic") ?? "").split(/[\s,]+/).filter((n) => SETTING_WORD.test(n))),
  ].slice(0, MAX_ADDITIONS);
  return {
    scope: word("dhcss", "agents"),
    maxAgeS: cap === null ? 3600 : /^\d{1,9}$/.test(cap) ? Number(cap) : null,
    credentialed: word("dhccr", "anonymous-only"),
    ignoreList: ignore === "on" || ignore === "true" ? true : ignore === "off" || ignore === "false" ? false : null,
    additions,
  };
}

function byCount(rows: HtmlCacheReason[]): HtmlCacheReason[] {
  return rows.sort((a, b) => b.count - a.count || a.name.localeCompare(b.name));
}

function withPrefix(stats: Record<string, unknown>, prefix: string): HtmlCacheReason[] {
  const rows: HtmlCacheReason[] = [];
  for (const name of Object.keys(stats)) {
    if (!name.startsWith(prefix)) continue;
    const value = count(stats, name);
    if (value > 0) rows.push({ name: name.slice(prefix.length), count: value });
  }
  return byCount(rows);
}

const ENGINE_REFUSALS: ReadonlyArray<readonly [string, string]> = [
  ["budget", "daemon_html_refused_budget"],
  ["url_disagree", "daemon_html_refused_url_disagree"],
  ["request_header", "daemon_html_refused_request_header"],
  ["auth", "daemon_html_refused_auth"],
  ["sidecar_write_failed", "daemon_html_sidecar_write_failed"],
];

/**
 * `previousServeUnavailable` is daemon_html_serve_unavailable at the previous
 * poll, null on the first. That counter only grows, so "serving is blocked
 * now" means it rose between two polls; otherwise it is history.
 */
export function htmlCacheServeUnavailable(stats: Record<string, unknown>): number {
  return count(stats, "daemon_html_serve_unavailable");
}

export function htmlCacheVariantsOnly(stats: Record<string, unknown>): number {
  return count(stats, "daemon_html_serve_cached_html_unavailable");
}

export function htmlCacheView(
  stats: Record<string, unknown>,
  mode: HtmlCacheMode = null,
  previousServeUnavailable: number | null = null,
  previousVariantsOnly: number | null = null,
  settings: HtmlCacheSettings | null = null,
): HtmlCacheView {
  const evaluated = count(stats, "daemon_html_evaluated");
  const wouldStore = count(stats, "daemon_html_would_store");
  const refused = count(stats, "daemon_html_refused");
  const reasons = withPrefix(stats, REFUSED_PREFIX);
  const unavailable = count(stats, "daemon_html_unavailable");
  const stored = count(stats, "daemon_html_stored");
  const fallthroughs = withPrefix(stats, FALLTHROUGH_PREFIX);
  const markdownServed = count(stats, "daemon_markdown_served");
  const markdownNotModified = count(stats, "daemon_markdown_not_modified");
  const serveUnavailable = count(stats, "daemon_html_serve_unavailable");
  const servedHtml = count(stats, "daemon_html_served_html");
  const agentHtmlRequests = count(stats, "daemon_html_agent_html_requests");
  const shadowSampled = count(stats, "daemon_html_shadow_sampled");
  const variantsOnlyTotal = count(stats, "daemon_html_serve_cached_html_unavailable");
  const htmlFallthroughs = withPrefix(stats, HTML_FALLTHROUGH_PREFIX);
  const cachedSeen = servedHtml > 0 || agentHtmlRequests > 0 || shadowSampled > 0 || variantsOnlyTotal > 0;
  const engineSeen =
    stored > 0 ||
    serveUnavailable > 0 ||
    markdownServed > 0 ||
    markdownNotModified > 0 ||
    fallthroughs.length > 0 ||
    cachedSeen;
  const effective: HtmlCacheMode = mode ?? (cachedSeen ? "serve-cached-html" : engineSeen ? "serve-variants" : null);
  const wouldServeHtml = count(stats, "daemon_html_would_serve_html");
  // The pages served to agents: signed, known by token, or preferring Markdown. Not the unclassed ones.
  const agentServed =
    count(stats, "daemon_html_served_html_c1") +
    count(stats, "daemon_html_served_html_c3") +
    count(stats, "daemon_html_served_html_markdown_preference");
  const active = effective !== "off";
  let state: HtmlCacheState = "off";
  if (mode === "off") state = "off";
  else if (evaluated > 0 || engineSeen) state = "reporting";
  else if (unavailable > 0) state = "unavailable";
  else if (mode === "report-only" || servesFromStore(mode)) state = "waiting";
  const storeRefusals: HtmlCacheReason[] = [];
  for (const [name, counter] of ENGINE_REFUSALS) {
    const value = count(stats, counter);
    if (value > 0) storeRefusals.push({ name, count: value });
  }
  byCount(storeRefusals);
  const warnings: HtmlCacheWarning[] = [];
  if (active) {
    for (const [name, text] of HTML_CACHE_WARNINGS) {
      const value = count(stats, name);
      if (value > 0) warnings.push({ name, count: value, text });
    }
  }
  return {
    state,
    evaluated,
    wouldStore,
    refused,
    unavailable,
    wouldStorePercent: evaluated > 0 ? Math.min(100, Math.round((wouldStore / evaluated) * 100)) : null,
    // The engine's own refusals are their own counters, not report reasons.
    reasons: reasons.filter((r) => !ENGINE_REFUSALS.some(([name]) => name === r.name)),
    mode: effective,
    stored,
    removed: count(stats, "daemon_html_removed"),
    removedOnRefusal: count(stats, "daemon_html_removed_on_refusal"),
    purgeRaceRefused: count(stats, "daemon_html_purge_race_refused"),
    restoreSkipped: count(stats, "daemon_html_restore_skipped"),
    notifySent: count(stats, "daemon_html_notify_sent"),
    notifyLimited: count(stats, "daemon_html_notify_limited"),
    markdownServed,
    markdownNotModified,
    markdownServedBr: count(stats, "daemon_markdown_served_br"),
    markdownServedGzip: count(stats, "daemon_markdown_served_gzip"),
    markdownServedIdentity: count(stats, "daemon_markdown_served_identity"),
    encodedCopyMissing: count(stats, "daemon_markdown_encoded_copy_missing"),
    encodedCopyUnbound: count(stats, "daemon_markdown_encoded_copy_unbound"),
    compressDemandSent: count(stats, "daemon_markdown_compress_demand_sent"),
    codedFallback: count(stats, "daemon_markdown_coded_fallback"),
    storeRefusals,
    fallthroughs,
    modeInferred: mode === null && effective !== null,
    servingBlocked:
      servesFromStore(effective) && previousServeUnavailable !== null && serveUnavailable > previousServeUnavailable,
    servingUnavailableTotal: servesFromStore(effective) ? serveUnavailable : 0,
    warnings,
    settings: servesFromStore(effective) ? settings : null,
    servedHtml,
    servedHtmlC1: count(stats, "daemon_html_served_html_c1"),
    servedHtmlC3: count(stats, "daemon_html_served_html_c3"),
    servedHtmlMarkdownPreference: count(stats, "daemon_html_served_html_markdown_preference"),
    servedHtmlUnclassed: count(stats, "daemon_html_served_html_unclassed"),
    agentHtmlRequests,
    hitSharePercent: agentHtmlRequests > 0 ? Math.round((agentServed / agentHtmlRequests) * 100) : null,
    shadowSampled,
    wouldServeHtml,
    wouldServeBodyDiffers: count(stats, "daemon_html_would_serve_body_differs"),
    wouldServePercent: shadowSampled > 0 ? Math.min(100, Math.round((wouldServeHtml / shadowSampled) * 100)) : null,
    wouldFallthroughs: withPrefix(stats, WOULD_FALLTHROUGH_PREFIX),
    htmlFallthroughs,
    invalidatedUnsafe: count(stats, "daemon_html_invalidated_unsafe"),
    freshBodyChanged: count(stats, "daemon_html_fresh_body_changed"),
    // Only when variants really are served: not while serving is blocked as well.
    variantsOnlyNow:
      effective === "serve-cached-html" &&
      previousVariantsOnly !== null &&
      variantsOnlyTotal > previousVariantsOnly &&
      !(previousServeUnavailable !== null && serveUnavailable > previousServeUnavailable),
    variantsOnlyTotal: effective === "serve-cached-html" && !(previousServeUnavailable !== null && serveUnavailable > previousServeUnavailable) ? variantsOnlyTotal : 0,
  };
}

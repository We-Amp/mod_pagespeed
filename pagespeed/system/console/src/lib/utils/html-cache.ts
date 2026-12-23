// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.

import { ApiError } from "$lib/api/client";
import { describeStat } from "$lib/data/stat-descriptions";
import { formatCount, formatDuration, formatShare } from "./format";
import { formatLocalMinute } from "./html-cache-latency";
import { htmlPagesServed } from "./cache-answered";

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
  heading: "HTML cache (experimental)",
  subtitle: "What the HTML cache stored and served, and why a page was not.",
  off: "Off (the default). Set DaemonHtmlCache report-only to see what could be cached. With an optimizer library configured (C API 1.14 or newer), report-only counts what the policy would store and writes a decision log under LogDir; without one it does nothing. Nothing is stored or served. Serving Markdown copies (serve-variants) needs C API 1.15 or newer.",
  unavailable:
    "Unavailable: a serving mode is set, but no optimizer is configured, the optimizer library is older than the HTML store policy, or this server (Envoy) has no HTML cache.",
  waiting: "On. No HTML response has been evaluated yet.",
  waitingReportOnly:
    "Report-only. No HTML response has been evaluated yet. Report-only reports only on Apache, nginx and IIS, with an optimizer library configured (C API 1.14 or newer). Without one, and on Envoy, which has no HTML cache, it does nothing and these counters stay at zero.",
  intro: "Report only: nothing is stored or served because of these numbers.",
  introServe:
    "Serve variants: where this server, the optimizer library (C API 1.15 or newer) and the optimizer support it and AgentOptimize is on, pages the policy allows are stored and requests that prefer Markdown are answered from the stored copy. Whether that is happening shows in the counters below and in the list of reasons serving may be off; otherwise the numbers are the report.",
  inferred: "(inferred from the counters)",
  decisionLog: "Per-request decisions are in the decision log under LogDir/daemon-html on the server.",
  unavailableSince: (n: number) =>
    `${n.toLocaleString("en-US")} ${n === 1 ? "request" : "requests"} could not use serving since the web server started or reloaded`,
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
  markdownCodings: "Markdown answers by compression",
  markdownBr: "brotli",
  markdownGzip: "gzip",
  markdownIdentity: "uncompressed",
  markdownRateLine: "Markdown requests answered from the cache",
  graceLine: "Answered past their lifetime, in the grace window",
  degraded: "Serving is not active",
  degradedIntro:
    "The module is not serving, so it runs as report-only. Usually one of these holds; the server log names which one:",
  degradedHistory: "Serving was not active at some point since the web server started or reloaded. If you have since fixed the cause, this count stops growing.",
  degradedCausesSummary: "Possible causes",
  degradedCauses: [
    "optimizer library below 1.15",
    "the optimizer does not derive Markdown copies of stored pages",
    "the optimizer runs with agent optimization off",
    "the optimizer's cache is not open",
  ],
  variantsOnly: "Optimizer library below 1.15: nothing is stored or served",
  variantsOnlyIntro:
    "The mode is serve-cached-html but the optimizer library is older than C API 1.15, so this server runs report-only: nothing is stored or served from the HTML cache, Markdown copies included. Update the optimizer library to serve.",
  variantsOnlyHistory:
    "HTML responses or Markdown requests were seen with the optimizer library below 1.15 at some point since the web server started or reloaded: nothing was stored or served then. If you have since updated the library, this count stops growing.",
  settingAgentDefaultOff: "off",
  settingIgnoreOn: "on",
  settingIgnoreOff: "off",
  settingNone: "none",
  settingUnknown: "unknown",
  settingsLibrary: "The credentialed option and the ignore list need optimizer C API 1.15, as serving does; with an older library nothing is stored or served.",
  servedByClassLine: "Every stored-page answer, HEAD requests included, by class of request",
  classC1: "signed AI agents",
  classC3: "known AI agents (by User-Agent)",
  classPreference: "Markdown preference, no copy sent",
  classUnclassed: "other requests",
  agentOptimizeOff: "With the module's AgentOptimize off, the module only reports and no counter shows it.",
  gapsHeading: "Serving is off because",
  gapFix: "Fix",
  gapNotes: "Notes",
  warnings: "Warnings",
  reasons: "Refusals at the store, by reason",
  reason: "Reason",
  count: "Responses",
} as const;

/** The page's own lines: the lead by mode, what serving needs, the settings and the counters. */
export const HTML_CACHE_PAGE_TEXT = {
  leadServing: (served: string) => `Serving stored pages. ${served} pages served from the cache since the web server started or reloaded.`,
  leadReportOnly: "Report only. Nothing is stored or served; this page shows what would be.",
  leadStopped: (why: string, served: string | null) =>
    `Not serving: ${why}.${served === null ? "" : ` ${served} pages were served from the cache since the web server started or reloaded.`}`,
  // A hit-path trip caps serving at serve-variants: stored pages stop, Markdown copies go on.
  leadHitPath: (served: string | null) =>
    `Not serving stored pages: the circuit breaker is tripped. Markdown copies are still served.${served === null ? "" : ` ${served} pages were served from the cache since the web server started or reloaded.`}`,
  stopped: {
    breaker: "the circuit breaker is tripped",
    "breaker-hit-path": "the circuit breaker is tripped",
    gap: "a requirement below is not met",
    blocked: "serving is not active now",
    "below-1.15": "the optimizer library is older than C API 1.15",
  } satisfies Record<HtmlCacheStop, string>,
  leadOff: "Off.",
  howToTurnOn: "How to turn the HTML cache on",
  requirements: "Needs an optimizer with C API 1.15 or later.",
  settingsHeading: "Current settings",
  servedTo: "Served to",
  servedToScope: { all: "every request", agents: "AI agents (signed or known by User-Agent), and requests that prefer Markdown" } as Readonly<Record<string, string>>,
  maxAge: "Maximum age",
  maxAgeNone: "no maximum (the origin's lifetime only)",
  agentDefault: "Lifetime for pages with no caching header (agents only)",
  withCookies: "Requests with cookies",
  withCookiesValue: {
    "anonymous-only": "stored and served only when every cookie is on the ignore list",
    "explicit-public": "also stored and served for a page the origin marks public or s-maxage",
  } as Readonly<Record<string, string>>,
  ignoreAnalytics: "Ignore analytics cookies",
  ignoreAdditions: "Cookie names added to the ignore list",
  removedAfterWrite: (n: string) =>
    `Write requests that clear a stored copy (if any): ${n}. A request other than GET, HEAD, OPTIONS or TRACE (for example a POST, PUT or DELETE) that is answered with a status from 200 to 399 removes the stored copy of the page it names, if there is one.`,
  allCounters: "All counters",
  counter: "Counter",
  value: "Value",
  meaning: "What it means",
  reasonsHeading: "Why pages were not served or stored",
} as const;

/** The reason codes in words; a code without one prints as the code. */
export const REASON_WORDS: Readonly<Record<string, string>> = {
  absent: "no stored copy",
  stale: "stored copy expired",
  capped: "older than the maximum age",
  client_no_cache: "client asked for a fresh copy",
  conditional: "conditional request",
  range: "range request",
  purged: "stored copy purged",
  vary: "response varies on more than its encoding",
  set_cookie: "response sets a cookie",
  private: "marked private",
  cookie_request: "request carries a cookie",
  auth: "request is authenticated",
  nonce_csp: "page uses a CSP nonce",
  size: "too large",
  // The rest, from the module's counter for each (stat-descriptions.ts), so no row shows a bare code.
  budget: "body buffer budget used up",
  content_type: "not sent as text/html",
  cors: "cross-origin request",
  credentialed: "stored copy may not answer a credentialed request",
  encoding: "origin sent the body compressed",
  headers: "a response header cannot be reproduced",
  headers_not_reproducible: "saved response headers could not be reproduced",
  legacy_entry: "stored by an older version, stored again on the next miss",
  mode: "lookup not read as one by the optimizer library",
  needs_validation: "stored copy must be checked with the origin first",
  no_lifetime: "no lifetime and nothing to revalidate with",
  no_rewriter_filter: "module's HTML rewriter not in the filter chain",
  no_transform: "request forbids transformation",
  nonce_link: "Link header uses a nonce",
  other: "a reason this module has no counter for",
  personalisation_signal: "page was made for one visitor (a form or token)",
  policy_mismatch: "stored under other cookie settings",
  busy: "stored copy held by another process",
  serve_queue_full: "no room to queue the read",
  sidecar_missing: "saved response headers missing",
  skew: "stored copy is newer than the request (a clock step)",
  status: "status not 200",
  url: "address has a query, a fragment, a percent sign or a path parameter, or is an optimized URL",
};

export function reasonWord(code: string): string {
  return Object.prototype.hasOwnProperty.call(REASON_WORDS, code) ? REASON_WORDS[code] : code;
}

export interface SettingRow {
  label: string;
  value: string;
  /** The value is a configuration word, set in code type. */
  code?: boolean;
}

/** "Current settings" as label and value rows, for the modes that store or serve. */
export function settingRows(st: HtmlCacheSettings, mode: HtmlCacheMode): SettingRow[] {
  const t = HTML_CACHE_PAGE_TEXT;
  const rows: SettingRow[] = [];
  if (mode === "serve-cached-html") {
    rows.push(
      Object.prototype.hasOwnProperty.call(t.servedToScope, st.scope)
        ? { label: t.servedTo, value: t.servedToScope[st.scope] }
        : { label: t.servedTo, value: st.scope, code: true },
    );
    rows.push({
      label: t.maxAge,
      value: st.maxAgeS === null ? HTML_CACHE_TEXT.settingUnknown : st.maxAgeS === 0 ? t.maxAgeNone : formatDuration(st.maxAgeS),
    });
  }
  if (servesFromStore(mode)) {
    rows.push({
      label: t.agentDefault,
      value:
        st.agentDefaultMaxAgeS === null
          ? HTML_CACHE_TEXT.settingUnknown
          : st.agentDefaultMaxAgeS === 0
            ? HTML_CACHE_TEXT.settingAgentDefaultOff
            : formatDuration(st.agentDefaultMaxAgeS),
    });
  }
  rows.push(
    Object.prototype.hasOwnProperty.call(t.withCookiesValue, st.credentialed)
      ? { label: t.withCookies, value: t.withCookiesValue[st.credentialed] }
      : { label: t.withCookies, value: st.credentialed, code: true },
  );
  rows.push({
    label: t.ignoreAnalytics,
    value: st.ignoreList === null ? HTML_CACHE_TEXT.settingUnknown : st.ignoreList ? HTML_CACHE_TEXT.settingIgnoreOn : HTML_CACHE_TEXT.settingIgnoreOff,
  });
  rows.push({ label: t.ignoreAdditions, value: st.additions.length === 0 ? HTML_CACHE_TEXT.settingNone : st.additions.join(", "), code: st.additions.length > 0 });
  return rows;
}

/** What stops serving now, in the modes that serve; the lead says it first. */
export type HtmlCacheStop = "breaker" | "breaker-hit-path" | "gap" | "blocked" | "below-1.15";

/**
 * Why serving is stopped now, or null: a tripped breaker, a requirement the
 * module reports missing, serving blocked since the previous poll, or a
 * library below 1.15 in serve-cached-html. A tripped breaker stops serving at
 * once, so it is named first. By its state: a content trip (or a record that
 * cannot be read) stops all serving; a hit-path trip caps the site at
 * serve-variants, so in serve-cached-html stored pages stop and Markdown
 * copies go on, and in serve-variants nothing changes.
 */
export function htmlCacheStop(
  view: Pick<HtmlCacheView, "mode" | "servingBlocked" | "variantsOnlyNow">,
  breaker: Pick<HtmlCacheBreakerView, "state" | "unreadable"> | null,
  blockingGaps: number,
): HtmlCacheStop | null {
  if (!servesFromStore(view.mode)) return null;
  if (breaker !== null) {
    if (breaker.unreadable || breaker.state === "content") return "breaker";
    if (view.mode === "serve-cached-html") return "breaker-hit-path";
  }
  if (view.variantsOnlyNow) return "below-1.15";
  if (view.servingBlocked) return "blocked";
  if (blockingGaps > 0) return "gap";
  return null;
}

/** The page's lead line by mode and state; null where the state's own sentence says it (waiting, unavailable). */
export function htmlCacheLead(
  view: Pick<HtmlCacheView, "state" | "mode" | "pagesServed" | "modeInferred">,
  stop: HtmlCacheStop | null = null,
): string | null {
  if (view.state === "off") return HTML_CACHE_PAGE_TEXT.leadOff;
  if (view.state !== "reporting") return null;
  const served = view.pagesServed > 0 ? formatCount(view.pagesServed) : null;
  if (stop === "breaker-hit-path") return HTML_CACHE_PAGE_TEXT.leadHitPath(served);
  if (stop !== null) {
    return HTML_CACHE_PAGE_TEXT.leadStopped(HTML_CACHE_PAGE_TEXT.stopped[stop], served);
  }
  if (view.mode === "report-only") return HTML_CACHE_PAGE_TEXT.leadReportOnly;
  if (view.mode === "serve-cached-html") {
    const lead = HTML_CACHE_PAGE_TEXT.leadServing(formatCount(view.pagesServed));
    // A mode read from the counters, not the configuration, is said to be inferred.
    return view.modeInferred ? `${lead} ${HTML_CACHE_TEXT.mode}: serve-cached-html ${HTML_CACHE_TEXT.inferred}.` : lead;
  }
  return null;
}

/**
 * The served count by class. Every stored page answered, GET or HEAD, is
 * counted in the total and in one class, so the classes sum to the total;
 * they differ only when the counters are read while one of them moves. The
 * split is shown when it is within that drift of the total.
 */
export function servedSplitAgrees(view: Pick<HtmlCacheView, "servedHtml" | "servedHtmlC1" | "servedHtmlC3" | "servedHtmlMarkdownPreference" | "servedHtmlUnclassed">): boolean {
  const sum = view.servedHtmlC1 + view.servedHtmlC3 + view.servedHtmlMarkdownPreference + view.servedHtmlUnclassed;
  if (sum === 0) return false;
  return Math.abs(sum - view.servedHtml) <= Math.max(2, view.servedHtml * 0.01);
}

export interface CounterRow {
  name: string;
  value: number;
  /** A count, or a time: Unix milliseconds or seconds (0: never set). */
  kind: "count" | "ms" | "s";
  meaning: string;
}

/** The gauges among the counters that hold a time, not a count. */
function counterKind(name: string, value: number): CounterRow["kind"] {
  if (name.startsWith(SERVE_GAP_PREFIX)) return "s";
  if (name.endsWith("_ms") && (value === 0 || value > 1e12)) return "ms";
  return "count";
}

/** Every HTML cache and Markdown counter the module reports, by name, with what it means. */
export function allHtmlCacheCounters(stats: Record<string, unknown>): CounterRow[] {
  return Object.keys(stats)
    .filter((n) => (n.startsWith("daemon_html_") || n.startsWith("daemon_markdown_")) && typeof stats[n] === "number" && Number.isFinite(stats[n]))
    .sort()
    .map((name) => {
      const value = stats[name] as number;
      return { name, value, kind: counterKind(name, value), meaning: describeStat(name) };
    });
}

/** A counter's value in words: a count, or a time in local time ("never" when unset). */
export function counterValueText(row: Pick<CounterRow, "value" | "kind">): string {
  if (row.kind === "count") return formatCount(row.value);
  if (row.value <= 0) return "never";
  return formatLocalMinute(row.kind === "s" ? row.value * 1000 : row.value);
}

/**
 * The request-policy reasons the module counts at the store and again at
 * every cache lookup (daemon_html_engine.cc, NoteEvaluatedRefused): their
 * counters do not add up to daemon_html_refused, so they are listed apart.
 */
export const LOOKUP_COUNTED_REASONS: ReadonlyArray<string> = ["request_header", "auth", "cookie_request", "path"];

const REFUSED_PREFIX = "daemon_html_refused_";
const FALLTHROUGH_PREFIX = "daemon_markdown_fallthrough_";
const HTML_FALLTHROUGH_PREFIX = "daemon_html_fallthrough_";
const WOULD_FALLTHROUGH_PREFIX = "daemon_html_would_fallthrough_";

/**
 * What keeps agent serving off, each with its fix: a copy of the module rows
 * of pagespeed/system/daemon_html_serve_gaps.cc, in its order. Each has a
 * gauge, daemon_html_serve_gap_<code>: the time (Unix seconds) a virtual host
 * was last seen with the gap. test/doctor/serve_gap_tables.py fails
 * CI when this copy drifts from the C++ table.
 */
export type HtmlCacheGapSeverity = "blocking" | "info" | "advisory";
export interface HtmlCacheGap {
  code: string;
  severity: HtmlCacheGapSeverity;
  what: string;
  fix: string;
}
// BEGIN SERVE GAP TABLE
export const HTML_CACHE_GAPS: ReadonlyArray<HtmlCacheGap> = [
  {
    code: "library_missing",
    severity: "blocking",
    what: "no optimizer library is loaded",
    fix: "Install pagespeed-optimizer, set DaemonSocketPath, then restart the web server.",
  },
  {
    code: "library_below_1_15",
    severity: "blocking",
    what: "the optimizer library is older than C API 1.15",
    fix: "Upgrade pagespeed-optimizer to C API 1.15 or later, restart it, then restart (not reload) the web server.",
  },
  {
    code: "module_agent_optimize_off",
    severity: "blocking",
    what: "AgentOptimize is off",
    fix: "Add AgentOptimize on next to DaemonHtmlCache, at server or virtual-host level.",
  },
  {
    code: "module_report_only",
    severity: "info",
    what: "DaemonHtmlCache is report-only",
    fix: "To serve agents, set DaemonHtmlCache serve-variants after reading the report-only counters.",
  },
  {
    code: "worker_config_missing",
    severity: "blocking",
    what: "the optimizer's pagespeed-shared.conf cannot be read",
    fix: "Start the optimizer on the volume named by DaemonVolumePath.",
  },
  {
    code: "worker_agent_optimize_off",
    severity: "blocking",
    what: "the optimizer runs with agent optimization off",
    fix: "Start the optimizer with --agent-optimize (Docker: PAGESPEED_AGENT_OPTIMIZE=true) and restart it.",
  },
  {
    code: "worker_html_mode",
    severity: "blocking",
    what: "the optimizer does not derive Markdown copies of stored pages",
    fix: "Upgrade pagespeed-optimizer (C API 1.17 derives them in html_mode full), or set html_mode to markdown-static on the optimizer.",
  },
  {
    code: "logdir_unset",
    severity: "advisory",
    what: "LogDir is not set, so the decision log is off",
    fix: "Set LogDir to a directory the web server user can write, for the decision log.",
  },
  {
    code: "policy_rule_refused",
    severity: "blocking",
    what: "a DaemonHtmlCachePolicy line was refused, so the HTML cache stores and serves nothing",
    fix: "Correct or remove the refused DaemonHtmlCachePolicy line named in the server's log, then restart the web server.",
  },
];
// END SERVE GAP TABLE

export const SERVE_GAP_PREFIX = "daemon_html_serve_gap_";

export interface HtmlCacheGaps {
  /** The module publishes the gap gauges (a module from before them does not). */
  known: boolean;
  /** What keeps serving off, in table order. */
  blocking: HtmlCacheGap[];
  /** Report-only by choice, and a missing LogDir: serving is not affected by them. */
  notes: HtmlCacheGap[];
}

/**
 * How long a gap counts as current after a virtual host was last seen with
 * it (kDaemonHtmlServeGapFreshS in daemon_html_serve_gaps.h). The module
 * stamps a gap at least every 30 seconds while it has traffic; a fixed gap is
 * no longer stamped and drops out of the list after this long.
 */
export const SERVE_GAP_FRESH_S = 600;

/**
 * The gaps seen recently, from GET /stats_json. Each gauge holds the time
 * (Unix seconds) a virtual host was last seen with the gap, 0 for never.
 * `nowMs` is the server's capture time (stats_json timestamp_ms), so the
 * browser's clock does not matter; without it the browser's is used.
 */
export function htmlCacheGaps(stats: Record<string, unknown>, nowMs: number = Date.now()): HtmlCacheGaps {
  const known = HTML_CACHE_GAPS.some((gap) => `${SERVE_GAP_PREFIX}${gap.code}` in stats);
  const nowS = Math.floor(nowMs / 1000);
  const set = HTML_CACHE_GAPS.filter((gap) => {
    const seenS = count(stats, `${SERVE_GAP_PREFIX}${gap.code}`);
    return seenS > 0 && nowS - seenS <= SERVE_GAP_FRESH_S;
  });
  return {
    known,
    blocking: set.filter((gap) => gap.severity === "blocking"),
    notes: set.filter((gap) => gap.severity !== "blocking"),
  };
}

/** Counters that should stay at zero; each is shown as a warning when it moves. */
export const HTML_CACHE_WARNINGS: ReadonlyArray<readonly [string, string]> = [
  ["daemon_html_sidecar_unpaired_stale", "Stored copies whose saved headers did not pair with them were found stale."],
  ["daemon_html_epoch_read_failed", "The purge record could not be read; the site's stored copies are treated as purged until it can."],
  ["daemon_html_epoch_write_failed", "A purge could not be recorded; the site's stored copies are treated as purged until it can."],
  ["daemon_html_purge_remove_failed", "A purged copy could not be removed from the cache."],
  ["daemon_html_refused_url_disagree", "The server and the module disagree about a request's URL, so nothing is stored for it."],
  ["daemon_html_hit_recorded", "A recording started for a request the stored page answered. Must stay at zero."],
  ["daemon_html_hit_forbidden_header", "A stored header block held a line a hit never carries (a cookie, a validator, a coding or a range); the hit was refused. Must stay at zero."],
  ["daemon_html_unexpected_validate", "A validation was asked for although the request ruled it out. Must stay at zero."],
  ["daemon_html_served_credentialed_refused", "A response the credentialed policy forbids was refused at the last step. Must stay at zero."],
  ["daemon_html_would_serve_body_differs", "A page the shadow sample says scope all would have served was answered by the origin with another body while still fresh. Expected near zero on pages that do not vary within their lifetime; read it, next to the would-serve count, before widening the scope to all."],
  ["daemon_html_invalidate_failed", "A stored page could not be removed after an unsafe request."],
  ["daemon_html_serve_cached_html_unavailable", "HTML responses and Markdown requests while the optimizer library is below 1.15: serve-cached-html runs report-only on every server, so nothing is stored or served."],
  ["daemon_html_breaker_file_unreadable", "The circuit breaker's record could not be read; the site ran report-only until it could."],
  ["daemon_html_trip_write_failed", "A circuit breaker trip could not be written to its record; the process stayed tripped and tried again."],
  ["daemon_html_fallthrough_mode", "The optimizer library did not read a lookup of the stored page as one although the module did. Must stay at zero."],
  ["daemon_html_fallthrough_other", "A lookup of the stored page went to the origin for a reason the optimizer library gave and this module has no counter for. Should stay at zero."],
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

/**
 * Whether the page names what serving needs: in a serving mode, unless pages
 * are being served with nothing stopping it, which shows the need is met.
 */
export function requirementShown(view: Pick<HtmlCacheView, "state" | "mode" | "pagesServed">, stop: HtmlCacheStop | null): boolean {
  if (!servesFromStore(view.mode)) return false;
  return !(view.state === "reporting" && stop === null && view.pagesServed > 0);
}

/** The serve-cached-html settings in force, read from the configuration; defaults fill what is not listed. */
export interface HtmlCacheSettings {
  scope: string;
  /** Seconds; 0 means no cap; null when the value could not be read. */
  maxAgeS: number | null;
  /** DaemonHtmlCacheAgentDefaultMaxAge: seconds; 0 means off; null when the value could not be read. */
  agentDefaultMaxAgeS: number | null;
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
  /** Largest first, ties by name; only reasons with a count. Counted at the store only. */
  reasons: HtmlCacheReason[];
  /** LOOKUP_COUNTED_REASONS with a count: counted at the store and at every lookup they block. */
  lookupReasons: HtmlCacheReason[];
  /** The refusals at the store not under a store reason: those for a lookup-counted reason. With the store reasons, adds up to `refused`. */
  refusedForLookupReasons: number;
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
  /** Unconditional Markdown requests (GET, no validators), each in exactly one bucket. */
  markdownUnconditional: MarkdownBuckets;
  /** Answered past their lifetime inside the grace window, and the refreshes that sent to the origin. */
  servedStaleGraceHtml: number;
  servedStaleGraceMarkdown: number;
  graceRefresh: number;
  /** Store refusals the engine counts itself (budget, URL disagreement, sidecar write). */
  storeRefusals: HtmlCacheReason[];
  /** Requests that fell through to the origin page, by reason; largest first. */
  fallthroughs: HtmlCacheReason[];
  /** True when the mode was inferred from the counters, not read from the configuration. */
  modeInferred: boolean;
  /** True in serve-variants while serving is blocked now: the counter rose since the previous sample. */
  servingBlocked: boolean;
  /** HTML responses that could not use serving since the web server started. */
  servingUnavailableTotal: number;
  /** Warning counters that moved. */
  warnings: HtmlCacheWarning[];
  /** The settings in force (serve-variants and serve-cached-html); null when unread. */
  settings: HtmlCacheSettings | null;
  /** serve-cached-html: stored pages answered, and by the class of request. */
  /** Every stored page answered, HEAD answers and Markdown-preferring requests included (the by-class split's whole). */
  servedHtml: number;
  /** HTML pages served from the cache, the figure every page gives (htmlPagesServed). */
  pagesServed: number;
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
 * (agents, 3600 s, no agent default, anonymous-only, ignore list on, no
 * additions) for an option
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
  const agentDefault = optionValue(text, "dhcadma");
  const ignore = word("dhcics", "on").toLowerCase();
  // Space separated; Envoy writes a comma list. Names the panel cannot show are left out of the list.
  const additions = [
    ...new Set((optionValue(text, "dhcic") ?? "").split(/[\s,]+/).filter((n) => SETTING_WORD.test(n))),
  ].slice(0, MAX_ADDITIONS);
  return {
    scope: word("dhcss", "agents"),
    maxAgeS: cap === null ? 3600 : /^\d{1,9}$/.test(cap) ? Number(cap) : null,
    agentDefaultMaxAgeS: agentDefault === null ? 0 : /^\d{1,9}$/.test(agentDefault) ? Number(agentDefault) : null,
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

/**
 * The module's two parts of the no_lifetime refusals (no caching header at
 * all, or one that gives no usable lifetime). They sum to no_lifetime, so a
 * module that counts them shows them in its place; an older one shows
 * no_lifetime alone.
 */
const NO_LIFETIME_PARTS: ReadonlyArray<string> = ["no_lifetime_absent", "no_lifetime_no_cache"];

function withNoLifetimeParts(rows: HtmlCacheReason[]): HtmlCacheReason[] {
  const split = rows.some((r) => NO_LIFETIME_PARTS.includes(r.name));
  return split ? rows.filter((r) => r.name !== "no_lifetime") : rows;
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
    // Counted at lookups too: listed with the other lookup-counted reasons.
    if (LOOKUP_COUNTED_REASONS.includes(name)) continue;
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
    reasons: withNoLifetimeParts(
      reasons.filter((r) => !ENGINE_REFUSALS.some(([name]) => name === r.name) && !LOOKUP_COUNTED_REASONS.includes(r.name)),
    ),
    lookupReasons: reasons.filter((r) => LOOKUP_COUNTED_REASONS.includes(r.name)),
    refusedForLookupReasons: Math.max(
      0,
      refused -
        withNoLifetimeParts(
          reasons.filter((r) => !ENGINE_REFUSALS.some(([name]) => name === r.name) && !LOOKUP_COUNTED_REASONS.includes(r.name)),
        ).reduce((sum, r) => sum + r.count, 0),
    ),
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
    markdownUnconditional: {
      hit: count(stats, "daemon_markdown_unconditional_hit"),
      missNoCopy: count(stats, "daemon_markdown_unconditional_miss_no_copy"),
      missNoPage: count(stats, "daemon_markdown_unconditional_miss_no_page"),
      missStalePage: count(stats, "daemon_markdown_unconditional_miss_stale_page"),
      excluded: count(stats, "daemon_markdown_unconditional_excluded"),
      unmapped: count(stats, "daemon_markdown_unconditional_unmapped"),
    },
    servedStaleGraceHtml: count(stats, "daemon_html_served_stale_grace_html"),
    servedStaleGraceMarkdown: count(stats, "daemon_html_served_stale_grace_markdown"),
    graceRefresh: count(stats, "daemon_html_grace_refresh"),
    storeRefusals,
    fallthroughs,
    modeInferred: mode === null && effective !== null,
    servingBlocked:
      servesFromStore(effective) && previousServeUnavailable !== null && serveUnavailable > previousServeUnavailable,
    servingUnavailableTotal: servesFromStore(effective) ? serveUnavailable : 0,
    warnings,
    settings: servesFromStore(effective) ? settings : null,
    servedHtml,
    pagesServed: htmlPagesServed(stats),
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

// ── Circuit breaker ─────────────────────────────────────────────────

/**
 * The HTML cache circuit breaker of this site (GET /html_cache_breaker). The
 * first move of a counter that correct code never moves trips the site: a
 * stored page that could reach another client drops it to report-only, a
 * fault of the cached-page path to serve-variants. It stays tripped, in every
 * server process and across restarts, until an operator re-arms it here.
 */
/**
 * The module's reason text when it refuses a re-arm from another address
 * while PublicAdminAccess is on ("Re-arm is accepted from the server itself
 * only while PublicAdminAccess is on.").
 */
const REARM_REFUSED_REASON = "accepted from the server itself only";

/** A re-arm the module refused because its admin pages are public: a 403 that carries its reason text. */
export function isRearmRefusal(e: unknown): boolean {
  return e instanceof ApiError && e.status === 403 && e.message.includes(REARM_REFUSED_REASON);
}

export const HTML_CACHE_BREAKER_TEXT = {
  heading: "Circuit breaker",
  tripped: "Tripped",
  since: "since",
  runsAt: "This site now runs at most",
  generation: "generation",
  classes: {
    content:
      "A stored page could have been answered to another client, so nothing is served from the cache and nothing is stored until the breaker is re-armed.",
    "hit-path":
      "The path that answers with stored pages misbehaved, so stored pages are no longer served; Markdown copies still are.",
  },
  unreadable:
    "The breaker's record beside the optimizer's volume cannot be read, so this site runs report-only until it can (fail closed). Re-arming writes a new record.",
  pending:
    "This server process tripped the breaker and could not write its record yet; it stays tripped and tries again at every breaker tick.",
  notPersisted: "The record is kept in this process's memory only: no volume path is configured.",
  rearm: "Re-arm",
  rearming: "Re-arming…",
  rearmContent: "Re-arming also purges this site's stored pages, so none stored before the trip is served again.",
  rearmFailed: "Re-arm failed",
  /**
   * On a console public by configuration Re-arm is not offered: a visitor
   * could undo a safety trip. The same instruction as the breaker finding's.
   */
  rearmPublic: "Re-arm from the server itself after the cause is fixed.",
  /** A re-arm answered 403: the server refuses remote re-arms while its admin pages are public. */
  rearmRefused:
    "Re-arm requests are accepted from the server itself only, because this server's admin pages are public (PublicAdminAccess on).",
  rearmRefusedDocLink: "The documentation",
  rearmRefusedDocRest: "gives the steps.",
  counters: {
    daemon_html_hit_forbidden_header: "a stored page held a header line a cached answer never carries",
    daemon_html_served_credentialed_refused: "the optimizer library allowed an answer the credential policy forbids",
    daemon_html_hit_recorded: "an answer from the cache was being recorded again",
    daemon_html_unexpected_validate: "the optimizer library asked for a validation the request ruled out",
  } as Record<string, string>,
} as const;

export type HtmlCacheBreakerClass = "content" | "hit-path";

export interface HtmlCacheBreakerView {
  /** The class this server process runs at. */
  state: HtmlCacheBreakerClass;
  /** The counter that tripped it ("" when the record cannot be read). */
  counter: string;
  /** What the counter means, in words ("" when unknown). */
  counterText: string;
  /** When it tripped, "YYYY-MM-DD HH:MM:SS UTC"; null when unknown. */
  since: string | null;
  /** When it tripped, epoch ms; null when unknown. */
  sinceMs: number | null;
  /** The mode the site runs at now. */
  mode: string;
  /** The record's generation (a decimal string: it is a 64-bit value). */
  generation: string;
  unreadable: boolean;
  /** Tripped here, not written to the record yet. */
  writePending: boolean;
  persisted: boolean;
  /** Whether the re-arm action applies, and what it must name. */
  rearmable: boolean;
  rearmGeneration: string;
  rearmTripTimeS: number;
}

const BREAKER_STATES = new Set(["armed", "hit-path", "content"]);

function breakerRecord(
  value: unknown,
): { generation: string; state: string; counter: string; trip_time_s: number } | null {
  if (value === null || typeof value !== "object") return null;
  const r = value as Record<string, unknown>;
  if (
    typeof r.generation !== "string" ||
    !/^\d{1,20}$/.test(r.generation) ||
    typeof r.state !== "string" ||
    !BREAKER_STATES.has(r.state) ||
    typeof r.counter !== "string" ||
    typeof r.trip_time_s !== "number" ||
    !Number.isSafeInteger(r.trip_time_s) ||
    r.trip_time_s < 0
  ) {
    return null;
  }
  return { generation: r.generation, state: r.state, counter: r.counter, trip_time_s: r.trip_time_s };
}

/** Unix seconds as "YYYY-MM-DD HH:MM:SS UTC"; null for 0. */
export function breakerTime(seconds: number): string | null {
  if (!Number.isSafeInteger(seconds) || seconds <= 0) return null;
  return `${new Date(seconds * 1000).toISOString().slice(0, 19).replace("T", " ")} UTC`;
}

/**
 * The breaker section from a GET /html_cache_breaker answer, or null: no
 * engine, an armed breaker, or an answer this console cannot read.
 */
export function htmlCacheBreakerView(answer: unknown): HtmlCacheBreakerView | null {
  if (answer === null || typeof answer !== "object") return null;
  const a = answer as Record<string, unknown>;
  if (a.available !== true) return null;
  const state = a.state;
  if (state !== "content" && state !== "hit-path") return null;
  const unreadable = a.unreadable === true;
  const record = breakerRecord(a.record);
  if (record === null && !unreadable) return null;
  const pending = a.write_pending === true ? breakerRecord(a.pending) : null;
  // The trip shown: the record's, else (not written yet) this process's own.
  const shown = record !== null && record.state !== "armed" ? record : pending;
  const counter = unreadable ? "" : (shown?.counter ?? "");
  const tripped = !unreadable && record !== null && record.state !== "armed";
  return {
    state,
    counter,
    counterText: HTML_CACHE_BREAKER_TEXT.counters[counter] ?? "",
    since: unreadable ? null : breakerTime(shown?.trip_time_s ?? 0),
    sinceMs: unreadable || breakerTime(shown?.trip_time_s ?? 0) === null ? null : (shown?.trip_time_s ?? 0) * 1000,
    mode: typeof a.mode === "string" ? a.mode : "",
    generation: record?.generation ?? "0",
    unreadable,
    writePending: pending !== null,
    persisted: a.persisted === true,
    // A record that cannot be read is cleared by naming generation 0 and
    // trip time 0; a trip still waiting to be written is not in the record,
    // so there is nothing to re-arm yet.
    rearmable: unreadable || tripped,
    rearmGeneration: unreadable ? "0" : (record?.generation ?? "0"),
    rearmTripTimeS: unreadable ? 0 : (record?.trip_time_s ?? 0),
  };
}

/** The one line the panel shows after a re-arm. */
export function rearmMessage(answer: unknown): string {
  if (answer === null || typeof answer !== "object") return HTML_CACHE_BREAKER_TEXT.rearmFailed;
  const a = answer as Record<string, unknown>;
  const message = typeof a.message === "string" && a.message !== "" ? a.message : "";
  if (a.success === true) return message || "Re-armed.";
  return message ? `${HTML_CACHE_BREAKER_TEXT.rearmFailed}: ${message}` : HTML_CACHE_BREAKER_TEXT.rearmFailed;
}

/** The module's buckets for an unconditional Markdown request (daemon_markdown_unconditional_*). */
export interface MarkdownBuckets {
  hit: number;
  missNoCopy: number;
  missNoPage: number;
  missStalePage: number;
  excluded: number;
  unmapped: number;
}

/**
 * The Markdown hit rate, in one sentence: the copies sent of the
 * unconditional Markdown requests the cache could have answered (hits and
 * the three misses), then the misses by cause, then the requests ruled out
 * (not counted in the rate). Null before any such request.
 */
export function markdownRateText(b: MarkdownBuckets): string | null {
  const could = b.hit + b.missNoCopy + b.missNoPage + b.missStalePage;
  if (could + b.excluded + b.unmapped === 0) return null;
  const parts: string[] = [];
  if (could > 0) {
    parts.push(`${formatCount(b.hit)} of ${formatCount(could)} (${formatShare((100 * b.hit) / could)})`);
    const misses = [
      [b.missNoCopy, "no Markdown copy yet"],
      [b.missNoPage, "no stored page"],
      [b.missStalePage, "stored page past its lifetime"],
    ] as const;
    const missed = misses.filter(([n]) => n > 0).map(([n, what]) => `${what} ${formatCount(n)}`);
    if (missed.length > 0) parts.push(`missed: ${missed.join(", ")}`);
  }
  // "more" only after a rate: without one there is nothing it adds to.
  if (b.excluded > 0) parts.push(`${formatCount(b.excluded)}${could > 0 ? " more" : ""} ruled out by the request or the configuration, not counted in the rate`);
  if (b.unmapped > 0) parts.push(`${formatCount(b.unmapped)} with a reason this module has no bucket for`);
  return `${parts.join("; ")}. Requests without If-None-Match or If-Modified-Since only, since the web server started or reloaded.`;
}

/** The grace window's serves and the refreshes it sent, in one sentence; null when nothing was answered stale. */
export function graceText(view: Pick<HtmlCacheView, "servedStaleGraceHtml" | "servedStaleGraceMarkdown" | "graceRefresh">): string | null {
  if (view.servedStaleGraceHtml + view.servedStaleGraceMarkdown + view.graceRefresh === 0) return null;
  return `${formatCount(view.servedStaleGraceHtml)} ${view.servedStaleGraceHtml === 1 ? "page" : "pages"} and ${formatCount(view.servedStaleGraceMarkdown)} Markdown ${view.servedStaleGraceMarkdown === 1 ? "copy" : "copies"}; ${formatCount(view.graceRefresh)} ${view.graceRefresh === 1 ? "refresh" : "refreshes"} sent to the origin to store them again.`;
}

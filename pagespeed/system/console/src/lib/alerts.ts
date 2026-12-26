// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.

/**
 * Overview findings: a fixed rule table evaluated on every overview sample.
 *
 * Each rule is one finding: a severity, a one-line why (`message`), the fix
 * (one sentence), and where to read more (`link` inside the console, `doc`
 * in the documentation). Rules read the module counters, the optimizer's
 * health and statistics, and the module's message log grouped by template.
 *
 * Rules are rate-based or state-based. A rate rule compares two consecutive
 * samples and fires on an increase of a counter (never on the first sample,
 * never on a counter that went backwards because a process restarted); it
 * then stays up for RATE_ALERT_HOLD_MS after the last time it fired, so a
 * single event does not flash for one refresh. A state rule fires while its
 * condition holds.
 *
 * A rule's check answers true (firing), false (clear) or undefined (its
 * inputs are missing: the optimizer is absent or older, the log could not be
 * read or was truncated, or this sample was transient). Undefined neither
 * raises the finding nor forgets an acknowledgement.
 *
 * An acknowledged finding moves out of the list until its condition clears;
 * a cleared finding forgets its acknowledgement, so it comes back armed. Both
 * endpoints are untrusted peers: every field is read through num() and type
 * guards and degrades to "no data"; message templates carry visitor-
 * controlled text and are only ever rendered as text.
 */

import type { DaemonHealthResponse, DaemonStatsResponse } from "$lib/api/types";
import { DOCS } from "$lib/data/product-facts-console";
import { capitalize, FAILED_FETCHES, UNUSABLE_RESOURCES } from "$lib/data/terms";
import { checkLabel, OPTIMIZER_NOT_ANSWERING, OPTIMIZER_NOT_ANSWERING_FIX } from "$lib/utils/daemon";
import { memoryAckStore, type AckStore } from "$lib/utils/finding-acks";
import type { Dialect } from "$lib/utils/dialect";
import { formatClock, formatShare } from "$lib/utils/format";
import { VOLUME_PROBLEM, volumeTrouble, volumeTroubleFix, volumeTroubleText, type VolumeTrouble } from "$lib/utils/optimizer-volume";
import { coveredWindowText, EMPTY_MESSAGE_TEXT, type MessageDigest, type MessageGroup } from "$lib/utils/message-groups";
import { serveClock, WARMUP_MS } from "$lib/utils/since";
import { isDirtyBuild } from "$lib/utils/versions";
import type { HtmlCacheBreakerView } from "$lib/utils/html-cache";
import { DUE_TO_LOAD, LOAD_MIN_COUNT, loadSkips, pastWarmup } from "$lib/utils/not-optimized";

/** What the daemon proxy said about the optimizer in one sample. */
export type DaemonAvailability =
  | "ok" // health answered
  | "not-configured" // no optimizer on this server (or no proxy in this build)
  | "unreachable" // configured but not answering
  | "unsupported" // the optimizer predates what this console reads
  | "transient"; // busy or failed this once; try again next refresh

/** Everything the rules read from one overview sample. */
export interface AlertSnapshot {
  /** Module counters (stats_json variables); null when that read failed. */
  module: Record<string, number> | null;
  daemon: DaemonAvailability;
  /** v1/daemon/health body when it answered, else null. */
  health: DaemonHealthResponse | null;
  /** v1/daemon/stats body when it answered, else null. */
  daemonStats: DaemonStatsResponse | null;
  /** Health answered but v1/daemon/stats is not provided by this optimizer. */
  daemonStatsUnsupported: boolean;
  /** Health answered with a version older than the console's minimum. */
  belowFloor: boolean;
  /** Epoch ms of the sample. */
  at?: number;
  /** The module's message log by template: undefined when not read, null when the read failed. */
  messages?: MessageDigest | null;
  /** The console's build stamp (the module and the console are built together). */
  buildStamp?: string;
  /** Epoch ms of the latest sample in which the optimizer did not answer; null when it always has. */
  daemonDownAt?: number | null;
  /**
   * The HTML cache breaker: its view when tripped, "armed" when not;
   * null when the read failed; undefined when not read (the configured
   * HTML cache mode is off, or not known yet).
   */
  breaker?: HtmlCacheBreakerView | "armed" | null;
  /** PublicAdminAccess is on: a re-arm from the console is refused. */
  publicByConfig?: boolean;
  /** daemon_html_serve_unavailable when this console was opened; null when not known. */
  serveUnavailableAtOpen?: number | null;
  /**
   * The host a per-host console shows; null or absent on the whole-server
   * console. The module log covers every host, so a per-host console says
   * its warning count is the whole server's.
   */
  scopeHost?: string | null;
  /** Whether the shown host's configuration loads a rule pack; undefined while that is not known. */
  hostLoadsRulePack?: boolean;
}

/**
 * What the tracker keeps of an earlier sample for windowed rules: its time
 * and the module counters those rules read, nothing else (never the message
 * log or the optimizer's answers), so a page left open keeps a small ring.
 */
export interface CounterSample {
  at_ms: number;
  counters: Record<string, number>;
}

export type AlertSeverity = "error" | "warning" | "info";

/** The setting a fix names, ready to paste, per web server syntax (only the servers that have it). */
export type Snippets = Partial<Record<Dialect, string>>;

export interface AlertRule {
  id: string;
  label: string;
  severity: AlertSeverity;
  kind: "rate" | "state";
  /**
   * `history` holds the time and the windowed counters of the earlier
   * samples that carried module counters, oldest first, reaching back just
   * past VOLUME_WINDOW_MS (for rules that judge a window rather than one step).
   */
  check: (cur: AlertSnapshot, prev: AlertSnapshot | null, history: readonly CounterSample[]) => boolean | undefined;
  /** The one-line why. */
  message: (cur: AlertSnapshot, prev: AlertSnapshot | null, history: readonly CounterSample[]) => string;
  /** The fix, in one sentence. */
  fix: string;
  /**
   * The fix for this sample, when the cause the message names calls for a
   * different one than `fix`; undefined keeps `fix`. The message and the fix
   * of one finding always describe the same cause.
   */
  fixFor?: (cur: AlertSnapshot, prev: AlertSnapshot | null, history: readonly CounterSample[]) => string | undefined;
  /**
   * What `fix` names, to paste: packaged defaults and generic placeholders,
   * as the product's own configuration files and documentation write them.
   * They belong to `fix`: a sample whose fix comes from `fixFor` shows none.
   */
  snippets?: Snippets;
  /** A console route with the detail, when one exists. */
  link?: string;
  /** The link for this sample, where the cause the message names is found elsewhere; undefined keeps `link`, null shows none. */
  linkFor?: (cur: AlertSnapshot) => string | null | undefined;
  /** A documentation page about it, when one exists. */
  doc?: string;
  /**
   * While it fires the product works at part strength (not a mere warning):
   * the overview's first word is "Needs attention" instead of "Working".
   */
  degraded?: boolean;
  /**
   * A state that is shown only once it has held at every sample for this
   * long (a passing burst is no finding); undefined shows it at once. Only
   * samples that confirm it count, and none may be further apart than
   * SUSTAIN_GAP_SAMPLES of the slower cadence's intervals (plus SUSTAIN_GAP_SLACK_MS).
   */
  sustainMs?: number;
  /** At most three lines of log text behind the written message (render as text; the page keeps them folded). */
  details?: (cur: AlertSnapshot, prev: AlertSnapshot | null) => string[];
  /** A count the overview's summary line states (recent-warnings only). */
  count?: (cur: AlertSnapshot, prev: AlertSnapshot | null) => number;
  /** What `count` counts, singular and plural ("warning", "warnings"). */
  countNoun?: (cur: AlertSnapshot, prev: AlertSnapshot | null) => CountNoun;
  /** The window `count` covers ("in the last 15 min", or since the log began when it is younger). */
  countWindow?: (cur: AlertSnapshot, prev: AlertSnapshot | null) => string;
}

export interface CountNoun {
  one: string;
  many: string;
}

export interface ActiveAlert {
  id: string;
  label: string;
  severity: AlertSeverity;
  message: string;
  fix: string;
  /** The rule's snippets, when the fix shown is the one they belong to. */
  snippets?: Snippets;
  link?: string;
  doc?: string;
  details: string[];
  /** The rule's count, when it has one (recent-warnings: warnings and errors in the window). */
  count?: number;
  /** What `count` counts: "warnings", or "warnings and errors" when errors are among them. */
  countNoun?: CountNoun;
  /** The window `count` covers, as a phrase ("in the last 15 min"). */
  countWindow?: string;
  /** Epoch ms when the finding started firing (kept while it keeps firing). */
  since: number;
  /** The rule's `degraded` mark (see AlertRule). */
  degraded?: boolean;
}

/** How long a rate finding stays up after the last time it fired. */
export const RATE_ALERT_HOLD_MS = 60_000;

/** How long all optimizer threads must stay busy before that is a finding. */
export const THREADS_BUSY_SUSTAIN_MS = 3 * 60_000;

/** The hold off the Overview, where samples are 30 s apart instead of 5 s. */
export const RATE_ALERT_HOLD_SLOW_MS = 90_000;

/** The Overview's sample interval (the shell's off the Overview is FINDINGS_INTERVAL_MS). */
export const OVERVIEW_SAMPLE_MS = 5_000;

/** The shell's sample interval off the Overview (utils/findings.ts samples at it). */
export const SHELL_SAMPLE_MS = 30_000;

/**
 * A state with `sustainMs` holds only over confirmed samples no further
 * apart than this many sample intervals, plus SUSTAIN_GAP_SLACK_MS for the
 * reads' own time: a gap (a hidden tab, samples without the figures) starts
 * the hold over. The interval is the slower cadence's (SHELL_SAMPLE_MS)
 * whatever the page: the shell's and the Overview's samples feed one
 * tracker, so opening the Overview (its first sample up to 30 s after the
 * shell's last) or an Overview read that takes long never drops a state
 * that is shown.
 */
export const SUSTAIN_GAP_SAMPLES = 2;
export const SUSTAIN_GAP_SLACK_MS = 5_000;

/** How far back the statistics log seeds a rise of `image-work-dropped`. */
export const SEED_WINDOW_MS = 60 * 60_000;

/**
 * A rate finding whose hold ran out: listed under the findings as "Earlier",
 * never counted and never part of the verdict. Kept while the console is
 * open; a new rise makes the finding active again.
 */
export interface EarlierFinding {
  id: string;
  label: string;
  severity: AlertSeverity;
  /** Epoch ms of the last rise seen. */
  lastSeen: number;
  /** Seeded from the statistics log rather than seen while the console was open. */
  fromLog?: boolean;
}

/** Optimizable requests within VOLUME_WINDOW_MS, all falling through, that mean the cache is not in use. */
export const VOLUME_MIN_REQUESTS = 50;

/** The window the in-place counters are judged over: the last 15 minutes. */
export const VOLUME_WINDOW_MS = 15 * 60_000;

/** At most this many earlier samples are kept for VOLUME_WINDOW_MS (one per 5 s needs 181). */
export const MAX_HISTORY = 1024;

/**
 * The module's cache-generation guard refusal (pagespeed/system/daemon_adapter.cc,
 * the cache-directory handshake), as a message template: the one log line
 * that means the web server and the optimizer disagree about the cache
 * location. Other "in-place optimization is OFF" refusals have other causes.
 */
export const VOLUME_GENERATION_TEMPLATE =
  "in-place optimization is OFF: the optimizer worker publishes cache directory generation N (cache_dir_generation) " +
  "and this module is built for generation N. The two cache layouts share nothing; nothing was opened and nothing " +
  "was created. Install a module and optimizer package pair that agree.";

/**
 * How the module's line starts when the configured path is in a cache
 * directory the optimizer has left (pagespeed/system/daemon_adapter.cc). The
 * old and the new path follow.
 */
export const VOLUME_MOVED_PREFIX = "in-place optimization is OFF: the optimizer worker's cache has moved and ";

const DOC_ACCESS = DOCS.access;
const DOC_MESSAGES = DOCS.messages;
const DOC_DIAGNOSE = DOCS.diagnose;

/** The breaker finding's fix, and its fix on a console whose re-arm requests are refused. */
export const BREAKER_FIX = "Open the HTML cache report to see why. Re-arm after the cause is fixed.";
export const BREAKER_FIX_PUBLIC =
  "Open the HTML cache report to see why. Re-arm from the server itself after the cause is fixed; the documentation gives the steps.";

function breakerMessage(b: HtmlCacheBreakerView): string {
  // The panel's form, date and time zone included: a trip can stay for days.
  const when = b.since === null ? "" : ` at ${b.since}`;
  const by = b.counter === "" || b.counter === "none" ? "" : ` by ${b.counter}`;
  const how = when === "" && by === "" ? "" : ` (tripped${when}${by})`;
  return `The HTML cache stopped serving stored pages for this host${how}.`;
}

/** A finite number at a dotted path of an untrusted value, else undefined. */
export function num(value: unknown, path: string): number | undefined {
  let v: unknown = value;
  for (const key of path.split(".")) {
    if (v === null || typeof v !== "object" || Array.isArray(v)) return undefined;
    v = (v as Record<string, unknown>)[key];
  }
  return typeof v === "number" && Number.isFinite(v) ? v : undefined;
}

/** Names of health checks that report a failure (`pass: false` or `false`). */
export function failedChecks(health: DaemonHealthResponse | null): string[] {
  const checks: unknown = health?.checks;
  if (checks === null || typeof checks !== "object" || Array.isArray(checks)) return [];
  return Object.entries(checks as Record<string, unknown>)
    .filter(
      ([, v]) =>
        v === false ||
        (v !== null && typeof v === "object" && (v as { pass?: unknown }).pass === false),
    )
    .map(([name]) => name);
}

function fmt(n: number): string {
  return n.toLocaleString("en-US");
}

function plural(n: number, one: string, many: string): string {
  return `${fmt(n)} ${n === 1 ? one : many}`;
}

function capText(s: string, max: number): string {
  return s.length > max ? `${s.slice(0, max)}…` : s;
}

/** Which part of a snapshot a counter is read from. */
type Source = (s: AlertSnapshot) => unknown;
const daemonStatsOf: Source = (s) => s.daemonStats;
const moduleOf: Source = (s) => s.module;

/**
 * Increase of a counter between the previous and the current sample;
 * undefined without a previous sample or when either side lacks the
 * counter; 0 when it went backwards (a restart).
 */
function rise(cur: AlertSnapshot, prev: AlertSnapshot | null, pick: Source, path: string): number | undefined {
  if (prev === null) return undefined;
  const c = num(pick(cur), path);
  const p = num(pick(prev), path);
  if (c === undefined || p === undefined) return undefined;
  return c > p ? c - p : 0;
}

function rose(cur: AlertSnapshot, prev: AlertSnapshot | null, pick: Source, path: string): boolean | undefined {
  const d = rise(cur, prev, pick, path);
  return d === undefined ? undefined : d > 0;
}

/** A share of failed resource fetches is a finding from this many failures ... */
export const FETCH_FAIL_MIN_COUNT = 10;
/** ... and this share of all fetches (a few failures in a long run are normal). */
export const FETCH_FAIL_MIN_SHARE = 0.2;

/**
 * The module's resource fetches with no usable outcome, of all it finished
 * (curl_fetch_ultimate_failure of it plus curl_fetch_ultimate_success);
 * undefined without both counters, while the web server warms up, or before
 * there are enough fetches to judge. `noAnswer` is the part that got no
 * answer at all (curl_fetch_failure_count: a fetch that could not start, a
 * failed connection, a timeout), which the module logs with its URL; the rest
 * was answered with an error status, which it logs only for the original of an
 * optimized URL.
 * `noAnswer` is undefined without that counter. `gone` is the part made for
 * an old rewritten address whose original no longer exists
 * (num_resource_fetches_original_gone): it is in curl_fetch_ultimate_failure
 * and asks for nothing, so it is taken out of `failed` and `total`; 0 on a
 * module that does not count it.
 */
function fetchFailureShare(s: AlertSnapshot): { failed: number; total: number; gone: number; noAnswer?: number } | undefined {
  if (!pastWarmup(s.module, s.at)) return undefined;
  const counted = num(s.module, "curl_fetch_ultimate_failure");
  const ok = num(s.module, "curl_fetch_ultimate_success");
  if (counted === undefined || ok === undefined) return undefined;
  const gone = Math.min(num(s.module, ORIGINAL_GONE) ?? 0, counted);
  const failed = counted - gone;
  const transport = num(s.module, "curl_fetch_failure_count");
  return { failed, total: failed + ok, gone, noAnswer: transport === undefined ? undefined : Math.min(transport, failed) };
}

/** Fetches for an old rewritten address whose original is gone; a module without it does not tell them apart. */
const ORIGINAL_GONE = "num_resource_fetches_original_gone";

const FETCH_FAIL_REPEAT = "A file that keeps failing is counted each time it is tried.";
const FETCH_FAIL_CAUSES = "Pages that link to files that are gone, or an origin this web server cannot reach, are the usual causes.";

/** The module's log line for a request whose original the origin answered with 404 or 410, at level info. */
export const GONE_LOG_HREF = "#/logs?source=module&level=info&q=serving%20404";
const GONE_IN_LOG =
  "Logs names, at level info, the old optimized URLs whose original is gone (\"serving 404\"): those need nothing.";
/** The module's warning for a request for an optimized URL whose original the origin refused (any other 4xx). */
const REFUSED_LOG = /^origin answered\b/;
const REFUSED_LOG_HREF = "#/logs?source=module&level=warning&q=origin%20answered";
/**
 * Its warning where the original could not be had for another reason: a 5xx,
 * or no answer. The rewritten file's name stands before it.
 */
const UNAVAILABLE_LOG = /\bResource based on .* but cannot access the original\b/;
/** `other`: said after the lines about gone originals. */
const errorAnswers = (other: boolean): string =>
  `Logs names ${other ? "other " : ""}error answers only for optimized URLs ("origin answered 403", or "cannot access the original" after a 5xx). ` +
  "After a 401, 403 or 429, let the origin accept this web server's own requests; after a 404, check the pages' links to files that are gone; " +
  "after a 5xx, check the origin.";

/**
 * Where the finding's evidence is: the log's warnings, or, when every fetch
 * got an answer, the lines that name such answers: "serving 404" (not a
 * warning) where the module does not count the gone originals apart, else
 * "origin answered". All warnings when the log has a line about an original
 * that could not be had, or was not read to its end. Null, no link, when the
 * whole log was read and names no such answer.
 */
function fetchFailureLink(s: AlertSnapshot): string | null | undefined {
  if (fetchFailureShare(s)?.noAnswer !== 0) return undefined;
  const log = s.messages;
  const has = (line: RegExp) => log?.groups.some((g) => line.test(g.template)) === true;
  if (has(UNAVAILABLE_LOG)) return undefined;
  if (num(s.module, ORIGINAL_GONE) === undefined) return GONE_LOG_HREF;
  if (has(REFUSED_LOG)) return REFUSED_LOG_HREF;
  return log != null && !log.truncated ? null : undefined;
}

/**
 * The fetch-failure finding's fix with the split known: which of the
 * failures Logs names, and what to check for the rest. Undefined without the
 * split (the rule's own fix then says it in general).
 */
function fetchFailureFix(s: AlertSnapshot): string | undefined {
  const share = fetchFailureShare(s);
  if (share?.noAnswer === undefined) return undefined;
  const logsPart = "Logs names the URLs that could not connect or timed out: let the web server reach the origin.";
  // Where the gone originals are counted apart, none of these failures is one of them.
  const statusPart = num(s.module, ORIGINAL_GONE) === undefined ? `${GONE_IN_LOG} ${errorAnswers(true)}` : errorAnswers(false);
  if (share.noAnswer === 0) return statusPart;
  return share.noAnswer >= share.failed ? logsPart : `${logsPart} ${statusPart}`;
}

/** Active/max connections from the stats block, else from health. */
function connections(s: AlertSnapshot): { active: number; max: number } | undefined {
  for (const source of [s.daemonStats, s.health]) {
    const active = num(source, "connections.active");
    const max = num(source, "connections.max");
    if (active !== undefined && max !== undefined) return { active, max };
  }
  return undefined;
}

/**
 * When the optimizer process started: its own started_at_ms, else the
 * sample time minus its health uptime (an optimizer from before
 * started_at_ms); undefined when neither is known.
 */
export function optimizerStartMs(s: AlertSnapshot): number | undefined {
  const started = num(s.daemonStats, "started_at_ms");
  if (started !== undefined && started > 0) return started;
  const uptime = num(s.health, "uptime_seconds");
  if (uptime !== undefined && uptime >= 0 && s.at !== undefined) return s.at - uptime * 1000;
  return undefined;
}

/**
 * Groups of the message log that pass `test`; undefined without a log, and
 * undefined when none passes but the module left rows out (a truncated
 * answer): an absent template may simply not have fit.
 */
function loggedGroups(s: AlertSnapshot, test: (group: MessageGroup) => boolean): MessageGroup[] | undefined {
  if (s.messages === undefined || s.messages === null) return undefined;
  const found = s.messages.groups.filter(test);
  if (found.length === 0 && s.messages.truncated) return undefined;
  return found;
}

// The module's admin-exposure warning (pagespeed/system/admin_site.cc), as it
// logs it at warning level:
//   "mod_pagespeed: admin handler '%s' received request from %s; intended for
//   loopback. Restrict access at the web-server layer (...). See https://..."
// The handler name and the client address (IPv4, IPv6 or "(unknown)") vary,
// so the template is matched by its fixed text, in order, around them.
const ADMIN_EXPOSURE_PREFIX = "mod_pagespeed: admin handler '";
const ADMIN_EXPOSURE_FROM = "' received request from ";
const ADMIN_EXPOSURE_LOOPBACK = "; intended for loopback.";

const isAdminExposure = (g: MessageGroup): boolean => {
  if (g.level !== "warning" && g.level !== "error" && g.level !== "fatal") return false;
  if (!g.template.startsWith(ADMIN_EXPOSURE_PREFIX)) return false;
  const from = g.template.indexOf(ADMIN_EXPOSURE_FROM, ADMIN_EXPOSURE_PREFIX.length);
  if (from === -1) return false;
  return g.template.indexOf(ADMIN_EXPOSURE_LOOPBACK, from + ADMIN_EXPOSURE_FROM.length) !== -1;
};

// The line the module logs at info level instead of that warning when the
// operator set PublicAdminAccess (pagespeed/system/admin_site.cc).
const ADMIN_PUBLIC_TEMPLATE = "mod_pagespeed: This console is public by configuration (PublicAdminAccess on).";

const isAdminPublic = (g: MessageGroup): boolean => g.level === "info" && g.template === ADMIN_PUBLIC_TEMPLATE;

/** The cache-generation refusal at warning or error level (never the start-up race lines). */
const isGenerationRefusal = (g: MessageGroup): boolean =>
  (g.level === "warning" || g.level === "error") && g.template === VOLUME_GENERATION_TEMPLATE;

/** The configured cache path is one the optimizer has left. */
const isVolumeMoved = (g: MessageGroup): boolean =>
  (g.level === "warning" || g.level === "error") && g.template.startsWith(VOLUME_MOVED_PREFIX);

const isVolumeRefusal = (g: MessageGroup): boolean => isGenerationRefusal(g) || isVolumeMoved(g);

/**
 * The refusal that holds now: the last one logged. An upgrade can log both,
 * first the different layouts and then the move.
 */
function currentVolumeRefusal(s: AlertSnapshot): MessageGroup | undefined {
  return (loggedGroups(s, isVolumeRefusal) ?? []).reduce<MessageGroup | undefined>(
    (last, g) => (last === undefined || g.lastMs > last.lastMs ? g : last),
    undefined,
  );
}

/** Every line the module logs while a process cannot use the optimizer's cache; it names the path. */
const isVolumeLine = (g: MessageGroup): boolean =>
  (g.level === "warning" || g.level === "error") &&
  ["in-place optimization waits for ", "nothing will be recorded for in-place optimization: ", "in-place optimization is OFF: "].some(
    (start) => g.template.startsWith(start),
  );

/**
 * What the module's statistics say about the optimizer's cache; null when
 * nothing is wrong with it. Also null when neither the console nor the module
 * gets an answer from the optimizer: that is the finding `daemon-unreachable`.
 * The console uses another socket than the module, so its own failure alone
 * says nothing about the cache.
 */
function currentVolumeTrouble(s: AlertSnapshot): VolumeTrouble | null {
  const trouble = volumeTrouble(s.module);
  return s.daemon === "unreachable" && trouble?.reason === VOLUME_PROBLEM.notAnswering ? null : trouble;
}

/**
 * Whether a log group is the evidence of a finding of its own (the
 * refusals to use the optimizer's cache, the admin-exposure warning): that finding states
 * the cause, so the group is not listed again under "Warnings in the log".
 * The admin warning stays an ordinary warning on a console that is public by
 * configuration, where its finding is off.
 */
function hasOwnFinding(s: AlertSnapshot, g: MessageGroup): boolean {
  if (isVolumeRefusal(g)) return true;
  if (isVolumeLine(g) && currentVolumeTrouble(s) !== null) return true;
  return isAdminExposure(g) && !s.messages?.groups.some(isAdminPublic);
}

/** A note's fix that is no fix: the note says what is so, and nothing needs doing if it is meant. */
export const NOTHING_TO_DO_IF_INTENDED = "Nothing to do if that is intended.";

/** Warning-or-worse groups seen within the window, with or without a finding of their own. */
function allRecentWarnings(s: AlertSnapshot): MessageGroup[] | undefined {
  if (s.messages === undefined || s.messages === null) return undefined;
  return s.messages.groups.filter((g) => g.level !== "info" && g.recent > 0);
}

/**
 * Warning-or-worse groups seen within the window that no other finding
 * reports, most frequent first: one cause is one finding. The module log
 * covers the whole server, and the module groups a message with its URLs
 * replaced by "URL", so most kinds cannot be put down to one host and are
 * counted on every console. The few that can (aboutAnotherHost) are left
 * out on the console of a host they are not about.
 */
function recentWarnings(s: AlertSnapshot): MessageGroup[] | undefined {
  return allRecentWarnings(s)
    ?.filter((g) => !hasOwnFinding(s, g) && !aboutAnotherHost(s, g))
    .sort((a, b) => b.recent - a.recent);
}

/** A host's own statistics log, by the name the module gives its file; the whole server's is named "global". */
const STATS_LOG_OF = /\/stats_log_([^\s;,]+?):?(?=[\s;,]|$)/;

/**
 * Whether a kind is certainly about another host than the per-host console's:
 * a rule pack, where this host's configuration loads none, or another host's
 * statistics log. Digit runs are "N" in a kind, so the hosts are compared
 * that way, and two that differ only in digits are not told apart. The log's
 * name ends in the port: "host:80", or "host_80" on Windows, where a file name
 * has no colon.
 */
function aboutAnotherHost(s: AlertSnapshot, g: MessageGroup): boolean {
  if (!s.scopeHost) return false;
  if (/^rule pack\b/.test(g.template)) return s.hostLoadsRulePack === false;
  const log = STATS_LOG_OF.exec(g.template)?.[1];
  if (log === undefined || log === "global") return false;
  const hostOnly = (name: string) => name.replace(/:(?:\d+|N)?$/, "").replace(/\d+/g, "N").toLowerCase();
  const logHost = log.includes(":") ? log : log.replace(/_(?:\d+|N)$/, "");
  return hostOnly(logHost) !== hostOnly(s.scopeHost);
}

/** What the recent groups count: "warnings and errors" when errors are among them, else "warnings". */
function recentNoun(groups: readonly MessageGroup[]): CountNoun {
  return groups.some((g) => g.level === "error" || g.level === "fatal")
    ? { one: "warning or error", many: "warnings and errors" }
    : { one: "warning", many: "warnings" };
}

/**
 * The window the recent-warning count covers (15 minutes, or less when the
 * retained log is younger) and, on a per-host console, whose log it is, in
 * one phrase: "in the server's log in the last 15 min", "in the whole
 * server's log kept since 09:30".
 */
function recentWindow(s: AlertSnapshot, longUnit = false): string {
  const log = !s.scopeHost ? "the log" : longUnit ? "the whole server's log" : "the server's log";
  const w = coveredWindowText(s.messages?.firstMs ?? null, s.at ?? Date.now(), VOLUME_WINDOW_MS, undefined, longUnit, log);
  return !s.scopeHost || w.includes(log) ? w : `in ${log} ${w}`;
}

const OPTIMIZABLE_FALLTHROUGH = [
  "ipro_daemon_fallthrough_css",
  "ipro_daemon_fallthrough_js",
  "ipro_daemon_fallthrough_image",
] as const;

/** The module counters the windowed rules read; the only ones a kept sample holds. */
const WINDOWED_COUNTERS = ["ipro_daemon_served", ...OPTIMIZABLE_FALLTHROUGH] as const;

/**
 * The only counters a finding can be seeded with: the two rate rules whose
 * counters the statistics log holds (`image-work-dropped` and the windowed
 * `volume-not-opened`). Every other rule starts when the console opens.
 */
export const SEEDED_COUNTERS: readonly string[] = [DUE_TO_LOAD, ...WINDOWED_COUNTERS];

/** One statistics-log reading: its time and the seeded counters it holds (a gap is left out). */
export interface LogReading {
  at_ms: number;
  counters: Record<string, number>;
}

/** The windowed counters of a sample's module answer; a missing or non-numeric one is left out. */
function windowedCounters(module: Record<string, number>): Record<string, number> {
  const out: Record<string, number> = {};
  for (const name of WINDOWED_COUNTERS) {
    const v = num(module, name);
    if (v !== undefined) out[name] = v;
  }
  return out;
}

/** Increase of a kept counter from one sample to the next; 0 when it went backwards (a restart). */
function counterRise(cur: CounterSample, prev: CounterSample, name: string): number | undefined {
  const c = cur.counters[name];
  const p = prev.counters[name];
  if (c === undefined || p === undefined) return undefined;
  return c > p ? c - p : 0;
}

/**
 * CSS/JS/image fall-throughs over the last VOLUME_WINDOW_MS when nothing at
 * all was served from the optimizer's cache in that time; 0 when something
 * was served; undefined unless the optimizer answers, BOTH the optimizer and
 * the module process started at least WARMUP_MS ago (each side falls through
 * legitimately while it warms up), a sample at least VOLUME_WINDOW_MS old
 * exists (a shorter stretch is no evidence), and every counter is reported
 * in every sample of the window. The rises are added sample to sample, so a
 * counter that went backwards in between counts as no rise.
 */
function fallthroughWithoutServes(cur: AlertSnapshot, history: readonly CounterSample[]): number | undefined {
  if (cur.daemon !== "ok" || cur.at === undefined || cur.module === null) return undefined;
  const optimizerStart = optimizerStartMs(cur);
  if (optimizerStart === undefined || cur.at - optimizerStart < WARMUP_MS) return undefined;
  const moduleStart = num(cur.module, "process_start_ms");
  if (moduleStart === undefined || moduleStart <= 0 || cur.at - moduleStart < WARMUP_MS) return undefined;
  const windowStart = cur.at - VOLUME_WINDOW_MS;
  let base = -1;
  for (let i = history.length - 1; i >= 0; i--) {
    if (history[i].at_ms <= windowStart) {
      base = i;
      break;
    }
  }
  if (base === -1) return undefined;
  const chain = [...history.slice(base), { at_ms: cur.at, counters: windowedCounters(cur.module) }];
  let served = 0;
  let fallthrough = 0;
  for (let i = 1; i < chain.length; i++) {
    const d = counterRise(chain[i], chain[i - 1], "ipro_daemon_served");
    if (d === undefined) return undefined;
    served += d;
    for (const name of OPTIMIZABLE_FALLTHROUGH) {
      const f = counterRise(chain[i], chain[i - 1], name);
      if (f === undefined) return undefined;
      fallthrough += f;
    }
  }
  return served === 0 ? fallthrough : 0;
}

/** The two admin paths as the packaged configurations name them. */
const ADMIN_PATHS = ["/pagespeed_admin", "/pagespeed_global_admin"] as const;
const NGINX_LOCAL = "{ allow 127.0.0.1; allow ::1; deny all; }";

export const ALERT_RULES: readonly AlertRule[] = [
  {
    id: "daemon-check-failed",
    label: "Optimizer health check failing",
    severity: "error",
    kind: "state",
    link: "#/optimizer",
    check: (cur) => (cur.health === null ? undefined : failedChecks(cur.health).length > 0),
    message: (cur) => {
      const names = failedChecks(cur.health);
      // The label says "failing"; the sentence names which.
      return `${names.length === 1 ? "Failing check" : "Failing checks"}: ${names.map(checkLabel).join(", ")}.`;
    },
    fix: "Optimizer status shows each check; the optimizer log usually names the cause.",
    doc: DOC_DIAGNOSE,
  },
  {
    id: "write-failures",
    label: "Optimizer write failures",
    severity: "error",
    kind: "rate",
    check: (cur, prev) => rose(cur, prev, daemonStatsOf, "alternates.write_failures"),
    message: (cur, prev) =>
      `The optimizer could not write ${plural(
        rise(cur, prev, daemonStatsOf, "alternates.write_failures") ?? 0,
        "optimized variant",
        "optimized variants",
      )} (${fmt(num(cur.daemonStats, "alternates.write_failures") ?? 0)} since it started).`,
    fix: "Check the free disk space and the permissions of the optimizer's cache directory.",
    doc: DOC_DIAGNOSE,
  },
  {
    id: "volume-not-opened",
    label: "Optimizer's cache not in use",
    severity: "error",
    kind: "rate",
    link: "#/logs?source=module&level=warning",
    doc: DOC_DIAGNOSE,
    check: (cur, _prev, history) => {
      if (currentVolumeTrouble(cur) !== null) return true;
      const fallthrough = fallthroughWithoutServes(cur, history);
      const counter = fallthrough === undefined ? undefined : fallthrough >= VOLUME_MIN_REQUESTS;
      if (counter === true) return true;
      const logged = loggedGroups(cur, isVolumeRefusal);
      if (logged !== undefined && logged.some((g) => g.recent > 0)) return true;
      if (logged === undefined && counter === undefined) return undefined;
      return false;
    },
    message: (cur, _prev, history) => {
      const trouble = currentVolumeTrouble(cur);
      if (trouble !== null) return volumeTroubleText(trouble);
      const refusal = currentVolumeRefusal(cur);
      if (refusal !== undefined && isVolumeMoved(refusal)) {
        return (
          "The web server is not using the optimizer's cache: the optimizer moved to a new cache directory, and " +
          "DaemonVolumePath still names the old one."
        );
      }
      if (refusal !== undefined) {
        return (
          "The web server is not using the optimizer's cache: the module logged that the module and optimizer " +
          "packages use different cache layouts, so it opened nothing."
        );
      }
      return (
        `The optimizer is answering, but none of the last ${fmt(fallthroughWithoutServes(cur, history) ?? 0)} ` +
        "CSS, JavaScript and image requests was served from its cache in the last 15 minutes."
      );
    },
    // The module's own line, as logged, behind the written sentence.
    details: (cur) => {
      if (currentVolumeTrouble(cur) !== null) {
        return (loggedGroups(cur, isVolumeLine) ?? [])
          .sort((a, b) => b.lastMs - a.lastMs)
          .slice(0, 3)
          .map((g) => capText(g.template, 400));
      }
      const refusal = currentVolumeRefusal(cur);
      return refusal === undefined ? [] : [capText(refusal.template, 400)];
    },
    // The path fix fits the counters and a moved cache; different layouts need other packages.
    fix: "Point the web server's DaemonVolumePath at the optimizer's cache directory (--cache-dir) followed by /cache.",
    // The packaged default of each install: the IIS line is the one its install guide gives.
    snippets: {
      apache: "ModPagespeedDaemonVolumePath /var/cache/pagespeed-optimizer/v4/cache",
      nginx: "pagespeed DaemonVolumePath /var/cache/pagespeed-optimizer/v4/cache;",
      iis: 'pagespeed DaemonVolumePath "C:\\ProgramData\\We-Amp\\PageSpeed\\optimizer\\cache"',
    },
    fixFor: (cur) => {
      const trouble = currentVolumeTrouble(cur);
      if (trouble !== null) return volumeTroubleFix(trouble);
      const refusal = currentVolumeRefusal(cur);
      return refusal !== undefined && isGenerationRefusal(refusal)
        ? "Install module and optimizer packages from the same release, then restart the web server and the optimizer."
        : undefined;
    },
  },
  {
    id: "daemon-unreachable",
    label: "Optimizer not answering",
    severity: "warning",
    kind: "state",
    degraded: true,
    link: "#/optimizer",
    check: (cur) => (cur.daemon === "transient" ? undefined : cur.daemon === "unreachable"),
    message: () => OPTIMIZER_NOT_ANSWERING,
    // No snippet: the packaged socket is the directive's built-in default, so pasting it changes nothing.
    fix: OPTIMIZER_NOT_ANSWERING_FIX,
    doc: DOC_DIAGNOSE,
  },
  {
    id: "daemon-outdated",
    label: "Optimizer outdated",
    severity: "warning",
    kind: "state",
    degraded: true,
    link: "#/optimizer",
    check: (cur) =>
      cur.daemon === "transient"
        ? undefined
        : cur.daemon === "unsupported" ||
          (cur.daemon === "ok" && (cur.daemonStatsUnsupported || cur.belowFloor)),
    message: (cur) => {
      const version = typeof cur.health?.version === "string" && cur.health.version ? ` (${cur.health.version})` : "";
      if (cur.belowFloor) {
        return `This optimizer version${version} is older than the oldest this console supports.`;
      }
      return `This optimizer version${version} does not provide the statistics this console reads, so its findings are off.`;
    },
    fix: "Update the optimizer package to the version released with this module.",
    doc: DOC_DIAGNOSE,
  },
  {
    id: "admin-exposed",
    label: "Admin console reachable from the network",
    severity: "warning",
    kind: "state",
    link: "#/logs?source=module&level=warning",
    doc: DOC_ACCESS,
    check: (cur) => {
      // A console declared public by configuration reports that instead.
      if (loggedGroups(cur, isAdminPublic)?.length) return false;
      const groups = loggedGroups(cur, isAdminExposure);
      return groups === undefined ? undefined : groups.length > 0;
    },
    message: (cur) => {
      const last = Math.max(0, ...(loggedGroups(cur, isAdminExposure) ?? []).map((g) => g.lastMs));
      return `An admin page was requested from an address other than this server itself${
        last > 0 ? ` (last at ${formatClock(last)})` : ""
      }.`;
    },
    fix:
      "Restrict the admin paths to trusted addresses at the web server, or acknowledge this if the console is " +
      "public on purpose.",
    snippets: {
      apache: ADMIN_PATHS.map((p) => `<Location ${p}>\n    Require local\n</Location>`).join("\n"),
      nginx: ADMIN_PATHS.map(
        (p) => `location = ${p} ${NGINX_LOCAL}\nlocation ^~ ${p}/ ${NGINX_LOCAL}`,
      ).join("\n"),
      iis: "pagespeed InfoUrlsLocalOnly on",
    },
  },
  {
    id: "admin-public",
    label: "This console is public by configuration",
    severity: "info",
    kind: "state",
    link: "#/logs?source=module&level=info",
    doc: DOC_ACCESS,
    check: (cur) => {
      const groups = loggedGroups(cur, isAdminPublic);
      return groups === undefined ? undefined : groups.length > 0;
    },
    // Not the label again: what it means for whoever opens the address.
    message: () => "PublicAdminAccess is on, so anyone who can reach this address can open the console.",
    fix: NOTHING_TO_DO_IF_INTENDED,
  },
  {
    id: "error-rate",
    label: "Optimizer errors",
    severity: "warning",
    kind: "rate",
    link: "#/logs?source=optimizer&level=error",
    check: (cur, prev) => rose(cur, prev, daemonStatsOf, "errors.total"),
    message: (cur, prev) =>
      `The optimizer reported ${plural(rise(cur, prev, daemonStatsOf, "errors.total") ?? 0, "new error", "new errors")} ` +
      `(${fmt(num(cur.daemonStats, "errors.total") ?? 0)} since it started).`,
    fix: "Logs (the optimizer's entries) lists the errors; most name the URL and the step that failed.",
  },
  {
    id: "origin-misconfiguration",
    label: "Origin sends compressed responses",
    severity: "warning",
    kind: "state",
    check: (cur) => {
      const v = num(cur.daemonStats, "errors.origin_misconfiguration");
      return v === undefined ? undefined : v > 0;
    },
    message: (cur) =>
      `The optimizer received ${plural(
        num(cur.daemonStats, "errors.origin_misconfiguration") ?? 0,
        "compressed origin response",
        "compressed origin responses",
      )} it cannot optimize.`,
    fix: "Configure the origin, or the proxy in front of it, to send uncompressed responses to the web server.",
  },
  {
    id: "fetch-failures",
    label: UNUSABLE_RESOURCES,
    severity: "warning",
    kind: "rate",
    link: "#/logs?source=module&level=warning",
    check: (cur, prev) => rose(cur, prev, moduleOf, "num_resource_fetch_failures"),
    message: (cur, prev) =>
      `The module could not use ${plural(
        rise(cur, prev, moduleOf, "num_resource_fetch_failures") ?? 0,
        "resource",
        "resources",
      )} for optimization: a failed fetch, or an answer that could not be cached ` +
      `(${fmt(num(cur.module, "num_resource_fetch_failures") ?? 0)} since the web server started or reloaded); ` +
      "those are served as the origin sent them.",
    fix: "Check that the web server itself can reach the origin for these URLs, and that they are sent with caching headers that allow storing them; Logs lists them.",
  },
  {
    id: "fetch-failure-share",
    label: "Many resource fetches fail",
    severity: "warning",
    kind: "state",
    link: "#/logs?source=module&level=warning",
    check: (cur) => {
      const share = fetchFailureShare(cur);
      if (share === undefined) return undefined;
      return share.failed >= FETCH_FAIL_MIN_COUNT && share.failed / share.total >= FETCH_FAIL_MIN_SHARE;
    },
    message: (cur) => {
      const { failed, total, gone, noAnswer } = fetchFailureShare(cur) ?? { failed: 0, total: 0, gone: 0 };
      const head =
        `${capitalize(FAILED_FETCHES)} since the web server started or reloaded: ${fmt(failed)} of ${fmt(total)} ` +
        `(${formatShare((failed / Math.max(1, total)) * 100)})`;
      const split =
        noAnswer === undefined
          ? ". Each is a failed connection, a timeout, or an error status such as 404"
          : `. ${fmt(noAnswer)} could not connect or timed out, ${fmt(failed - noAnswer)} ${
              failed - noAnswer === 1 ? "was" : "were"
            } answered with an error status such as 404`;
      const old = gone === 0 ? "" : ` Not counted here: ${fmt(gone)} for an old optimized URL whose original is gone; those need nothing.`;
      return `${head}${split}. Those resources are served as they are. ${FETCH_FAIL_REPEAT}${old}`;
    },
    fix: `Logs names the URLs that could not be fetched at all. ${GONE_IN_LOG} ${FETCH_FAIL_CAUSES}`,
    fixFor: fetchFailureFix,
    linkFor: fetchFailureLink,
  },
  {
    id: "browser-stopped",
    label: "Browser analysis stopped",
    severity: "warning",
    kind: "state",
    check: (cur) => {
      const browser: unknown = cur.health?.browser;
      if (browser === null || typeof browser !== "object") return undefined;
      const b = browser as { enabled?: unknown; chrome_running?: unknown };
      return b.enabled === true && b.chrome_running === false;
    },
    message: () =>
      "Browser analysis is on but the browser is not running; the optimizer falls back to heuristic analysis.",
    fix: "Restart the optimizer; if the browser keeps stopping, its log says why it exits.",
  },
  {
    id: "thread-saturation",
    label: "Optimizer threads busy",
    severity: "warning",
    kind: "state",
    // A burst of image work fills the threads for a moment: that is the
    // optimizer at work, said as a note on the optimizer's card. Only
    // threads that stay busy at every sample for a while are a finding.
    sustainMs: THREADS_BUSY_SUSTAIN_MS,
    check: (cur) => {
      const size = num(cur.daemonStats, "thread_pool.size");
      const inflight = num(cur.daemonStats, "thread_pool.inflight");
      if (size === undefined || inflight === undefined) return undefined;
      return size > 0 && inflight >= size;
    },
    message: (cur) =>
      `All ${fmt(num(cur.daemonStats, "thread_pool.size") ?? 0)} optimizer threads were busy at every check for ` +
      `${THREADS_BUSY_SUSTAIN_MS / 60_000} min or more (${fmt(num(cur.daemonStats, "thread_pool.inflight") ?? 0)} in progress now); ` +
      "new work waits until current jobs finish.",
    fix: "If this persists, give the optimizer more threads or a machine with more cores.",
  },
  {
    id: "connection-saturation",
    label: "Optimizer connections",
    severity: "warning",
    kind: "state",
    check: (cur) => {
      const c = connections(cur);
      if (c === undefined) return undefined;
      return c.max > 0 && c.active / c.max > 0.9;
    },
    message: (cur) => {
      const c = connections(cur) ?? { active: 0, max: 0 };
      const pct = c.max > 0 ? Math.round((c.active / c.max) * 100) : 0;
      return `Optimizer connections are at ${pct}% (${fmt(c.active)} of ${fmt(c.max)}); many clients are using the optimizer's management API at once (consoles, scrapers or monitors).`;
    },
    fix: "If this persists, check what keeps connections open to the optimizer's management API, such as extra consoles or a monitor polling too often. The connection limit has a fixed cap, and web server notifications use a separate listener.",
  },
  {
    id: "optimizer-restarted",
    label: "Optimizer recently started",
    severity: "info",
    kind: "state",
    link: "#/optimizer",
    check: (cur) => {
      if (cur.daemon === "transient") return undefined;
      if (cur.daemon !== "ok") return false;
      const start = optimizerStartMs(cur);
      if (start === undefined || cur.at === undefined) return undefined;
      const age = cur.at - start;
      if (age < -5 * 60_000) return undefined; // clock skew, not a start time
      return age < WARMUP_MS;
    },
    message: (cur) => {
      const age = (cur.at ?? 0) - (optimizerStartMs(cur) ?? 0);
      const minutes = Math.floor(Math.max(0, age) / 60_000);
      const when = minutes < 1 ? "less than a minute ago" : `${minutes} min ago`;
      // Serve counters with a start of their own survive the restart.
      const what = serveClock(cur.daemonStats).event === "optimizer" ? "its statistics cover" : "the counts of its own work cover";
      return `The optimizer started ${when}; ${what} only the time since then.`;
    },
    fix: "Expected after an update or a planned restart. If it restarts on its own, the optimizer log says why.",
  },
  {
    id: "daemon-recovered",
    label: "Optimizer did not answer earlier",
    severity: "info",
    kind: "state",
    link: "#/optimizer",
    doc: DOC_DIAGNOSE,
    check: (cur) => {
      if (cur.daemon === "transient") return undefined;
      if (cur.daemon !== "ok") return false;
      if (cur.daemonDownAt === undefined || cur.at === undefined) return undefined;
      if (cur.daemonDownAt === null) return false;
      return cur.at - cur.daemonDownAt < WARMUP_MS;
    },
    message: (cur) => `The optimizer did not answer at ${formatClock(cur.daemonDownAt ?? 0)}; it is answering again.`,
    fix: "Nothing to do if it was restarting; if this repeats, check the optimizer's service log around that time.",
  },
  {
    id: "dirty-build",
    label: "Development build",
    severity: "info",
    kind: "state",
    link: "#/about",
    check: (cur) => (cur.buildStamp === undefined ? undefined : isDirtyBuild(cur.buildStamp)),
    message: (cur) =>
      `This module and console were built from a source tree with uncommitted changes (${cur.buildStamp ?? ""}).`,
    fix: "Run a released package on servers that matter; a build like this cannot be traced to a release.",
  },
  {
    id: "recent-warnings",
    label: "Warnings in the log",
    severity: "info",
    kind: "state",
    link: "#/logs?source=module&level=warning",
    doc: DOC_MESSAGES,
    check: (cur) => {
      const groups = recentWarnings(cur);
      return groups === undefined ? undefined : groups.length > 0;
    },
    message: (cur) => {
      const groups = recentWarnings(cur) ?? [];
      const total = groups.reduce((n, g) => n + g.recent, 0);
      const noun = recentNoun(groups);
      // Said when the log holds more than this finding counts, so the two numbers can differ in the open.
      const all = allRecentWarnings(cur) ?? [];
      const others = all.some((g) => aboutAnotherHost(cur, g));
      const own = all.some((g) => hasOwnFinding(cur, g));
      const elsewhere =
        own && others
          ? ", besides those with a finding of their own and those about another host"
          : own
            ? ", besides those with a finding of their own"
            : others
              ? ", besides those about another host"
              : "";
      return `${plural(total, noun.one, noun.many)} ${recentWindow(cur, true)}, of ${plural(groups.length, "kind", "kinds")}${elsewhere}.`;
    },
    // A kind whose message is empty reads as the Logs page shows it, never as a bare count.
    details: (cur) =>
      (recentWarnings(cur) ?? [])
        .slice(0, 3)
        .map((g) => `×${fmt(g.recent)} ${g.template.trim() === "" ? EMPTY_MESSAGE_TEXT : capText(g.template, 160)}`),
    count: (cur) => (recentWarnings(cur) ?? []).reduce((n, g) => n + g.recent, 0),
    countNoun: (cur) => recentNoun(recentWarnings(cur) ?? []),
    countWindow: (cur) => recentWindow(cur),
    fix: "See Logs, grouped by kind. Kinds that need action get their own finding.",
  },
  {
    id: "html-cache-tripped",
    label: "HTML cache breaker tripped",
    severity: "warning",
    kind: "state",
    degraded: true,
    link: "#/html-cache",
    doc: DOCS.htmlCacheBreaker,
    check: (cur) => (cur.breaker === undefined || cur.breaker === "armed" ? false : cur.breaker === null ? undefined : true),
    message: (cur) =>
      typeof cur.breaker === "object" && cur.breaker !== null
        ? breakerMessage(cur.breaker)
        : "The HTML cache stopped serving stored pages for this host.",
    fix: BREAKER_FIX,
    fixFor: (cur) => (cur.publicByConfig === true ? BREAKER_FIX_PUBLIC : undefined),
  },
  {
    id: "html-cache-serve-unavailable",
    label: "HTML cache could not serve",
    severity: "info",
    kind: "state",
    link: "#/html-cache",
    check: (cur) => {
      const now = num(cur.module, "daemon_html_serve_unavailable");
      const atOpen = cur.serveUnavailableAtOpen;
      if (now === undefined || atOpen === undefined || atOpen === null) return undefined;
      return now > atOpen;
    },
    message: (cur) => {
      const n = (num(cur.module, "daemon_html_serve_unavailable") ?? 0) - (cur.serveUnavailableAtOpen ?? 0);
      return `${plural(n, "HTML request", "HTML requests")} could not be answered from the HTML cache since this console was opened.`;
    },
    fix: "The HTML cache report lists the causes.",
  },
  {
    id: "image-work-dropped",
    label: "Image work dropped under load",
    severity: "warning",
    kind: "rate",
    link: "#/savings",
    // Silent while the web server warms up: a cold start sheds work on purpose.
    // Silent too while the skips are too few, or too small a share, to be
    // worth a change (loadSkips, the same test Savings applies).
    check: (cur, prev) => {
      if (!pastWarmup(cur.module, cur.at)) return undefined;
      const skips = loadSkips(cur.module);
      if (skips !== null && !skips.worthChanging) return false;
      return rose(cur, prev, moduleOf, DUE_TO_LOAD);
    },
    message: (cur, prev) =>
      `The server was too busy to optimize ${plural(rise(cur, prev, moduleOf, DUE_TO_LOAD) ?? 0, "image", "images")} ` +
      `since the last refresh (${fmt(num(cur.module, DUE_TO_LOAD) ?? 0)} since the web server started or reloaded); those are served as they are.`,
    fix: "Raise ImageMaxRewritesAtOnce (default 8) if the server has spare CPU, or add capacity; Savings shows the current value.",
  },
];

const SEVERITY_RANK: Record<AlertSeverity, number> = { error: 0, warning: 1, info: 2 };

/** Errors, then warnings, then info; rule order is kept within a severity. */
export function rankAlerts(alerts: readonly ActiveAlert[]): ActiveAlert[] {
  return [...alerts].sort((a, b) => SEVERITY_RANK[a.severity] - SEVERITY_RANK[b.severity]);
}

/** A finding needs action (warning or error); an info item is a note, never counted as a finding. */
export const needsAction = (a: Pick<ActiveAlert, "severity">): boolean => a.severity !== "info";

export interface HealthSummary {
  text: string;
  level: "healthy" | "info" | "warning" | "error";
}

/**
 * One line for the top of the overview: how many findings need action, how
 * many notes there are, the recent-warning count whenever that note is
 * present (listed or acknowledged), and how many are acknowledged. Notes
 * (info items) are never counted as findings. Missing data never reads as
 * health: an unreadable message log is "Findings unavailable", never
 * "Nothing needs action".
 */
export function healthSummary(
  alerts: readonly ActiveAlert[],
  moduleOk: boolean,
  acknowledged: readonly ActiveAlert[] = [],
  logUnavailable = false,
  logOff = false,
): HealthSummary {
  const recent = [...alerts, ...acknowledged].find((a) => a.id === "recent-warnings");
  const n = recent?.count;
  const noun = recent?.countNoun ?? { one: "warning", many: "warnings" };
  const window = recent?.countWindow ?? "in the last 15 min";
  const warnings = n === undefined ? "" : ` · ${fmt(n)} ${n === 1 ? noun.one : noun.many} ${window}`;
  const acked = acknowledged.length > 0 ? ` · ${acknowledged.length} acknowledged` : "";
  const action = alerts.filter(needsAction).length;
  const notes = alerts.length - action;
  const noted = notes === 0 ? "" : notes === 1 ? " · 1 note" : ` · ${notes} notes`;
  if (alerts.length === 0) {
    if (!moduleOk) return { text: "Module statistics unavailable", level: "warning" };
    if (logOff) return { text: "No findings from the module log: it is turned off on this console", level: "info" };
    if (logUnavailable) return { text: "Findings unavailable: the module log could not be read", level: "info" };
  }
  if (action === 0) return { text: `Nothing needs action${noted}${warnings}${acked}`, level: notes > 0 ? "info" : "healthy" };
  const head = action === 1 ? "1 finding needs action" : `${action} findings need action`;
  const level = alerts.some((a) => a.severity === "error") ? "error" : "warning";
  return { text: `${head}${noted}${warnings}${acked}`, level };
}

interface RuleState {
  since: number;
  lastFired: number;
  message: string;
  fix: string;
  link?: string;
  snippets?: Snippets;
  details: string[];
  count?: number;
  countNoun?: CountNoun;
  countWindow?: string;
}

/** Evaluates the rules sample by sample; keeps firing state and acknowledgements. */
export class AlertTracker {
  private prev: AlertSnapshot | null = null;
  /** Time and windowed counters of earlier samples with module counters, oldest first. */
  private history: CounterSample[] = [];
  private readonly state = new Map<string, RuleState>();
  private readonly earlierById = new Map<string, EarlierFinding>();
  constructor(
    private readonly rules: readonly AlertRule[] = ALERT_RULES,
    private readonly holdMs: number = RATE_ALERT_HOLD_MS,
    private readonly acks: AckStore = memoryAckStore(),
  ) {}

  /**
   * Evaluate one sample; returns the findings that are not acknowledged,
   * ranked. `holdMs` is the hold for this sample's cadence and `sampleMs`
   * the cadence itself (the Overview's 5 s samples, or the shell's 30 s
   * ones).
   */
  evaluate(cur: AlertSnapshot, nowMs: number, holdMs: number = this.holdMs, sampleMs: number = OVERVIEW_SAMPLE_MS): ActiveAlert[] {
    const maxGapMs = SUSTAIN_GAP_SAMPLES * Math.max(sampleMs, SHELL_SAMPLE_MS) + SUSTAIN_GAP_SLACK_MS;
    for (const rule of this.rules) {
      const result = rule.check(cur, this.prev, this.history);
      const st = this.state.get(rule.id);
      if (result === true) {
        this.earlierById.delete(rule.id);
        const fixFor = rule.fixFor?.(cur, this.prev, this.history);
        const linkFor = rule.linkFor?.(cur);
        // A sustained state counts from its first confirmed sample, and starts over after a gap.
        const continues = st !== undefined && (rule.sustainMs === undefined || nowMs - st.lastFired <= maxGapMs);
        this.state.set(rule.id, {
          since: continues ? st.since : nowMs,
          lastFired: nowMs,
          message: rule.message(cur, this.prev, this.history),
          fix: fixFor ?? rule.fix,
          link: linkFor === undefined ? rule.link : (linkFor ?? undefined),
          snippets: fixFor === undefined ? rule.snippets : undefined,
          details: rule.details ? rule.details(cur, this.prev) : [],
          count: rule.count ? rule.count(cur, this.prev) : undefined,
          countNoun: rule.countNoun ? rule.countNoun(cur, this.prev) : undefined,
          countWindow: rule.countWindow ? rule.countWindow(cur, this.prev) : undefined,
        });
        continue;
      }
      if (st !== undefined && rule.kind === "rate" && nowMs - st.lastFired < holdMs) {
        continue; // held: keep showing the last message
      }
      if (st !== undefined && rule.kind === "rate") {
        // The hold ran out: the finding is over, listed as earlier.
        this.earlierById.set(rule.id, { id: rule.id, label: rule.label, severity: rule.severity, lastSeen: st.lastFired });
      }
      if (st !== undefined && rule.kind === "state" && result === undefined) {
        continue; // transient sample: keep showing the last state and message
      }
      this.state.delete(rule.id);
      if (result === false) this.acks.delete(rule.id); // cleared: re-arm
    }
    this.prev = cur;
    this.remember(cur);
    return this.visible();
  }

  /** The findings of the last evaluation that are not acknowledged, ranked. */
  visible(): ActiveAlert[] {
    return rankAlerts(this.active().filter((a) => !this.acks.has(a.id)));
  }

  /** The findings of the last evaluation that are acknowledged, ranked. */
  acknowledged(): ActiveAlert[] {
    return rankAlerts(this.active().filter((a) => this.acks.has(a.id)));
  }

  acknowledge(id: string): void {
    this.acks.add(id);
  }

  unacknowledge(id: string): void {
    this.acks.delete(id);
  }

  /** Rate findings that were up and are over, the latest first. */
  earlier(): EarlierFinding[] {
    return [...this.earlierById.values()].sort((a, b) => b.lastSeen - a.lastSeen);
  }

  /** Forget the previous sample: the next one is a baseline for rate rules. */
  resetBaseline(): void {
    this.prev = null;
    this.history = [];
  }

  /**
   * Seed the two rules the statistics log can feed, from its readings
   * (oldest first): the windowed counters join the history, so
   * `volume-not-opened` judges its 15 minutes on the first live sample; a
   * rise of `image-work-dropped` within SEED_WINDOW_MS is listed as earlier
   * (an event that is over does not raise the verdict; a rise that goes on
   * shows on the next live samples). Returns whether anything was seeded.
   */
  seed(readings: readonly LogReading[], nowMs: number): boolean {
    const usable = readings.filter((r) => r.at_ms <= nowMs).sort((a, b) => a.at_ms - b.at_ms);
    if (usable.length === 0) return false;
    let lastRise: number | undefined;
    for (let i = 1; i < usable.length; i++) {
      const c = usable[i].counters[DUE_TO_LOAD];
      const p = usable[i - 1].counters[DUE_TO_LOAD];
      // The log has no rewritten count: the skips' count alone must be worth a change.
      if (c !== undefined && p !== undefined && c > p && c >= LOAD_MIN_COUNT && usable[i].at_ms >= nowMs - SEED_WINDOW_MS) lastRise = usable[i].at_ms;
    }
    const rule = this.rules.find((r) => r.id === "image-work-dropped");
    if (lastRise !== undefined && rule !== undefined && !this.state.has(rule.id)) {
      this.earlierById.set(rule.id, { id: rule.id, label: rule.label, severity: rule.severity, lastSeen: lastRise, fromLog: true });
    }
    const live = this.history[0]?.at_ms ?? Infinity;
    const older = usable
      .filter((r) => r.at_ms < live && WINDOWED_COUNTERS.every((n) => r.counters[n] !== undefined))
      .map((r) => ({ at_ms: r.at_ms, counters: Object.fromEntries(WINDOWED_COUNTERS.map((n) => [n, r.counters[n]])) }));
    const windowStart = nowMs - VOLUME_WINDOW_MS;
    let drop = 0;
    while (drop + 1 < older.length && older[drop + 1].at_ms <= windowStart) drop++;
    this.history = [...older.slice(drop), ...this.history].slice(-MAX_HISTORY);
    return lastRise !== undefined || older.length > 0;
  }

  /**
   * Keep the time and the windowed counters of `cur` when it carries module
   * counters, and drop every sample older than the newest one at least
   * VOLUME_WINDOW_MS old. A clock that went backwards starts the history
   * afresh.
   */
  private remember(cur: AlertSnapshot): void {
    if (cur.module === null || cur.at === undefined) return;
    const last = this.history[this.history.length - 1];
    if (last !== undefined && cur.at < last.at_ms) this.history = [];
    this.history.push({ at_ms: cur.at, counters: windowedCounters(cur.module) });
    const windowStart = cur.at - VOLUME_WINDOW_MS;
    let drop = 0;
    while (drop + 1 < this.history.length && this.history[drop + 1].at_ms <= windowStart) drop++;
    if (this.history.length - drop > MAX_HISTORY) drop = this.history.length - MAX_HISTORY;
    if (drop > 0) this.history = this.history.slice(drop);
  }

  private active(): ActiveAlert[] {
    const out: ActiveAlert[] = [];
    for (const rule of this.rules) {
      const st = this.state.get(rule.id);
      if (st === undefined) continue;
      // Judged on confirmed samples only: a sample without the figures adds no time.
      if (rule.sustainMs !== undefined && st.lastFired - st.since < rule.sustainMs) continue;
      out.push({
        id: rule.id,
        label: rule.label,
        severity: rule.severity,
        message: st.message,
        fix: st.fix,
        snippets: st.snippets,
        link: st.link,
        doc: rule.doc,
        details: st.details,
        count: st.count,
        countNoun: st.countNoun,
        countWindow: st.countWindow,
        since: st.since,
        ...(rule.degraded === true ? { degraded: true } : {}),
      });
    }
    return out;
  }
}

// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.

/**
 * The HTML cache page's answers: what happened to HTML pages, the hit rate
 * by who asked, and why pages were not served or stored.
 *
 * Page counts come from the HTML latency histograms (one sample per counted
 * HTML page, daemon_html_latency.cc): served, looked up and not served, not
 * eligible, not looked up. Markdown answers have their own histogram and are
 * outside that whole. The reasons come from the statistics: the store's
 * refusals (once per origin response, daemon_html_refused_<reason>) and the
 * fall-throughs (once per lookup, daemon_html_fallthrough_<reason>).
 */

import { TERMS } from "$lib/data/terms";
import { formatCount, formatShare } from "./format";
import { reasonWord } from "./html-cache";
import { sampleCount, type LatencySamples } from "./html-cache-latency";

const H = {
  servedAgent: "daemon_html_latency_served_agent_us",
  servedOther: "daemon_html_latency_served_browser_us",
  missAgent: "daemon_html_latency_miss_agent_us",
  missOther: "daemon_html_latency_miss_browser_us",
  ineligible: "daemon_html_latency_ineligible_us",
  uncached: "daemon_html_latency_uncached_us",
  markdown: "daemon_html_latency_markdown_served_us",
  ineligibleAgent: "daemon_html_latency_ineligible_agent_us",
  ineligibleOther: "daemon_html_latency_ineligible_browser_us",
  uncachedAgent: "daemon_html_latency_uncached_agent_us",
  uncachedOther: "daemon_html_latency_uncached_browser_us",
} as const;

export const OUTCOME_TEXT = {
  glance: "HTML cache at a glance",
  happened: "What happened to HTML pages",
  wouldHappen: "What would happen",
  byClass: "HTML cache hit rate, by who asked",
  happenedByClass: "What happened, by who asked",
  hitRate: "HTML cache hit rate",
  under100: "Cached pages ready in under 100 ms",
  stored: "Stored after a fetch",
  topFix: "Top reason to fix",
  none: "None",
  noneLine: "No row below is something this console suggests changing.",
  tooFew: "Too few pages yet",
  // The threshold stated, as the image-job table states its own.
  tooFewBase: (min: string, seen: string) => `Shown from ${min} timed pages served from the cache; ${seen} so far.`,
  part: "Part",
  count: "Pages",
  share: "Share",
  whoAsked: "Who asked",
  agents: TERMS.knownAiAgents,
  agentsWithSigned: "AI agents (signed or known by User-Agent)",
  others: "Other visitors",
  traffic: "Traffic by who asked",
  lookedUp: "Looked up",
  signedNone: "Signed AI agents: none seen.",
  whatToChange: "What to change",
  whyNot: "Why pages were not served or stored",
  expected: "Expected, no change needed",
  fixable: "You can change these",
  reason: "Reason",
  longestScale: "Bars are scaled to the longest row.",
  bar: "Bar",
  notEligibleNote: "Counted per lookup. A request can count more than once, so no shares.",
  sinceStart: "Since the web server started or reloaded.",
  notGet: (n: string, serving: boolean) =>
    `Not a GET: ${n} pages checked for storing.${
      serving ? " Methods other than GET or HEAD are not looked up; those are in 'Not looked up' above." : ""
    }`,
  lookupNote: (pages: string) =>
    `Counted per lookup. A page can be looked up more than once, so this is more than the ${pages} pages above.`,
  markdownNote: (n: number) =>
    `Not in these figures: ${formatCount(n)} Markdown ${n === 1 ? "answer" : "answers"} sent from the cache. ${
      n === 1 ? "It is" : "They are"
    } sent as stored and ${n === 1 ? "is" : "are"} not rewritten.`,
  // daemon_html_fresh_body_changed: a page stored again whose new body differs
  // from the stored one, fetched while the stored copy was still inside the
  // lifetime the origin declared. The maximum age is what fetches a page
  // early, so a count equal to the capped lookups is most likely those pages.
  freshChanged: (n: string, sameAsCapped: boolean) =>
    sameAsCapped
      ? `Stored again with another body inside the origin's own lifetime: ${n}, as many as the pages ${reasonWord("capped")}, so most likely those: fetched again once the maximum age expired them, the origin sent another body. Without the maximum age the older copy would have been served until the origin's lifetime ran out.`
      : `Stored again with another body inside the origin's own lifetime: ${n}. The origin sent a different page before the lifetime it declared had run out.`,
} as const;

// ── Outcomes ─────────────────────────────────────────────────────────

export type OutcomeKey = "served" | "miss" | "ineligible" | "uncached";

/** The four parts of the whole, each with its name, its meaning and its part class (theme.css). */
export const OUTCOME_PARTS: readonly { key: OutcomeKey; label: string; legend: string; cls: string }[] = [
  { key: "served", label: "Served from the cache", legend: "The stored copy of the origin's page, rewritten by the module.", cls: "part-1" },
  {
    key: "miss",
    label: "Looked up, not served",
    legend: "No usable stored copy, or the lookup could not run. The origin answered.",
    cls: "part-2",
  },
  {
    key: "ineligible",
    label: "Not eligible",
    legend:
      "The request was not eligible for the HTML cache: a cookie, a sign-in, a conditional or range request, or a URL or scope outside what the HTML cache handles.",
    cls: "part-3",
  },
  {
    key: "uncached",
    label: "Not looked up",
    legend:
      "Requests the cache never considers, for example methods other than GET or HEAD and pages on a host where the HTML cache is not set to serve.",
    cls: "part-4",
  },
];

/** Counted pages per outcome and class, from the histogram counts of one read (or one window). */
export interface OutcomeCounts {
  servedAgent: number;
  servedOther: number;
  missAgent: number;
  missOther: number;
  ineligible: number;
  uncached: number;
  markdown: number;
  /** The class split of "not eligible" and "not looked up"; null when the module has none, or it does not add up. */
  split: { ineligibleAgent: number; ineligibleOther: number; uncachedAgent: number; uncachedOther: number } | null;
}

export function outcomeCounts(samples: LatencySamples): OutcomeCounts {
  const n = (name: string) => sampleCount(samples.get(name));
  const ineligible = n(H.ineligible);
  const uncached = n(H.uncached);
  const split = {
    ineligibleAgent: n(H.ineligibleAgent),
    ineligibleOther: n(H.ineligibleOther),
    uncachedAgent: n(H.uncachedAgent),
    uncachedOther: n(H.uncachedOther),
  };
  // The class twins count the same pages as their totals; a module without
  // them (or with class counting off) has none. A total and its twin are two
  // counts, read one after the other, so a page can land between the reads:
  // a drift of max(2, 1%) still agrees, as the served split allows; past it
  // only the totals are shown.
  const near = (a: number, b: number) => Math.abs(a - b) <= Math.max(2, b * 0.01);
  const agrees =
    near(split.ineligibleAgent + split.ineligibleOther, ineligible) && near(split.uncachedAgent + split.uncachedOther, uncached);
  const hasAny = [H.ineligibleAgent, H.ineligibleOther, H.uncachedAgent, H.uncachedOther].some((h) => samples.has(h));
  return {
    servedAgent: n(H.servedAgent),
    servedOther: n(H.servedOther),
    missAgent: n(H.missAgent),
    missOther: n(H.missOther),
    ineligible,
    uncached,
    markdown: n(H.markdown),
    split: agrees && (hasAny || ineligible + uncached === 0) ? split : null,
  };
}

export interface OutcomePartView {
  key: OutcomeKey;
  label: string;
  legend: string;
  cls: string;
  count: number;
}

/** The whole of the six HTML histograms in four parts; Markdown answers are not in it. */
export function outcomeParts(c: OutcomeCounts): OutcomePartView[] {
  const counts: Record<OutcomeKey, number> = {
    served: c.servedAgent + c.servedOther,
    miss: c.missAgent + c.missOther,
    ineligible: c.ineligible,
    uncached: c.uncached,
  };
  return OUTCOME_PARTS.map((p) => ({ ...p, count: counts[p.key] }));
}

export function outcomeTotal(c: OutcomeCounts): number {
  return c.servedAgent + c.servedOther + c.missAgent + c.missOther + c.ineligible + c.uncached;
}

/** A share with both of its numbers; percent null when the whole is 0. */
export interface Share {
  part: number;
  whole: number;
  percent: number | null;
}

export function share(part: number, whole: number): Share {
  const w = Number.isFinite(whole) ? Math.max(0, whole) : 0;
  const p = Math.min(Number.isFinite(part) ? Math.max(0, part) : 0, w);
  return { part: p, whole: w, percent: w > 0 ? (p / w) * 100 : null };
}

/** The HTML cache hit rate: pages served of pages looked up. */
export function hitRate(c: OutcomeCounts, who: "all" | "agents" | "others" = "all"): Share {
  const served = who === "agents" ? c.servedAgent : who === "others" ? c.servedOther : c.servedAgent + c.servedOther;
  const miss = who === "agents" ? c.missAgent : who === "others" ? c.missOther : c.missAgent + c.missOther;
  return share(served, served + miss);
}

/** A share in words with its base: "57% (26,552 of 45,110 pages looked up)". */
export function baseText(s: Share, noun: string): string {
  return `${formatCount(s.part)} of ${formatCount(s.whole)} ${noun}`;
}

/** The cached-pages tile: shown from this many pages served. */
export const UNDER_MIN_PAGES = 100;

export interface ClassRow {
  key: "agents" | "others";
  testid: string;
  served: number;
  miss: number;
  /** Null without the class split. */
  ineligible: number | null;
  uncached: number | null;
  hit: Share;
}

export function classRows(c: OutcomeCounts): ClassRow[] {
  return [
    {
      key: "agents",
      testid: "hit-rate-agents",
      served: c.servedAgent,
      miss: c.missAgent,
      ineligible: c.split?.ineligibleAgent ?? null,
      uncached: c.split?.uncachedAgent ?? null,
      hit: hitRate(c, "agents"),
    },
    {
      key: "others",
      testid: "hit-rate-others",
      served: c.servedOther,
      miss: c.missOther,
      ineligible: c.split?.ineligibleOther ?? null,
      uncached: c.split?.uncachedOther ?? null,
      hit: hitRate(c, "others"),
    },
  ];
}

// ── Reasons ──────────────────────────────────────────────────────────

/**
 * The reason codes by list and group. The request side is the module's
 * "ineligible" group (daemon_html_latency.cc, kReasonRows) and the request
 * refusals of the store; the store side is its response refusals
 * (rewrite_stats.cc, kDaemonHtmlRefusedReasons). "You can change these" holds
 * only the operator's own settings and a page with no caching header; a code
 * in neither group shows under "Expected".
 */
export const REASON_GROUPS = {
  notEligible: {
    expected: [
      "cookie_request",
      "auth",
      "auth_request",
      "credentialed",
      "client_no_cache",
      "conditional",
      "range",
      "method",
      "cors",
      "no_transform",
      "internal",
      "url_disagree",
      "path",
      "request_header",
    ],
    fixable: ["scope", "rule_off", "rule_noncanonical"],
    // A defect counter, not a setting: the page warns on it ("Must stay at
    // zero"), and no list shows it.
    defect: ["mode"],
  },
  notStored: {
    expected: [
      "private",
      "no_store",
      "set_cookie",
      "vary",
      "headers",
      "nonce_csp",
      "nonce_link",
      "cookie_echo",
      "personalisation_signal",
      "status",
      "incomplete",
      "content_type",
      "encoding",
      "url",
      "size",
      "no_lifetime_no_cache",
    ],
    fixable: ["no_lifetime_absent"],
  },
} as const satisfies Record<string, { expected: readonly string[]; fixable: readonly string[]; defect?: readonly string[] }>;

const REQUEST_SIDE: ReadonlySet<string> = new Set([
  ...REASON_GROUPS.notEligible.expected,
  ...REASON_GROUPS.notEligible.fixable,
  ...REASON_GROUPS.notEligible.defect,
]);

/** Kept from the top reason to fix: the serve scope is the operator's choice, not a defect to fix. */
const NOT_A_FIX: readonly string[] = ["scope"];

/** The refusals counted at the store and again at every lookup they block (daemon_html_engine.cc, NoteEvaluatedRefused). */
const LOOKUP_COUNTED: readonly string[] = ["request_header", "auth", "cookie_request", "path"];

/** Store refusals the engine counts outside daemon_html_evaluated (not a response the policy judged). */
const ENGINE_ONLY: readonly string[] = ["budget", "url_disagree", "no_lifetime"];

/** Row names in this page's sentence case; the rest from REASON_WORDS, then the code. */
const ROW_WORDS: Readonly<Record<string, string>> = {
  method: "Not a GET",
  no_lifetime_absent: "No caching header",
  no_lifetime_no_cache: "A caching header that allows no reuse",
  scope: "Outside the serve scope",
  rule_off: "Turned off by a policy rule",
  rule_noncanonical: "Path not in canonical form",
  no_store: "marked no-store",
  auth_request: "request is authenticated",
  internal: "internal request the server does not vouch for",
  request_header: "request header the cache key does not hold",
  url_disagree: "server and module disagree about the URL",
  path: "path the cache refuses",
  incomplete: "response did not finish",
  cookie_echo: "page echoes an ignored cookie's value",
};

/** Under a row: what it means or what changes it. */
const ROW_NOTES: Readonly<Record<string, string>> = {
  capped: "Set by DaemonHtmlCacheMaxAge.",
  private: "The origin marks these pages as not to be stored.",
  no_store: "The origin marks these pages as not to be stored.",
  cookie_request: "The decision log names the cookie.",
  no_lifetime_no_cache: "no-cache, max-age=0 or an expired Expires.",
  no_lifetime_absent:
    "Give these pages a lifetime at the origin, or set `DaemonHtmlCacheAgentDefaultMaxAge` to store them for agents.",
  scope: "Set by DaemonHtmlCacheServeScope.",
  rule_off: "Set by a DaemonHtmlCachePolicy rule.",
  rule_noncanonical: "With DaemonHtmlCachePolicy rules set, a path not in canonical form is kept out.",
};

function sentence(text: string): string {
  return text.length === 0 ? text : text[0].toUpperCase() + text.slice(1);
}

/** A reason in words, in sentence case; a code without words prints as the code. */
export function rowLabel(code: string): string {
  if (Object.prototype.hasOwnProperty.call(ROW_WORDS, code)) return sentence(ROW_WORDS[code]);
  const word = reasonWord(code);
  return word === code ? code : sentence(word);
}

export interface RankedRow {
  code: string;
  label: string;
  count: number;
  /** Share of the list's base, 0..100; null in a list without shares. */
  percent: number | null;
  note: string | null;
}

export interface RankedGroup {
  kind: "expected" | "fixable";
  rows: RankedRow[];
}

export interface RankedList {
  id: "not-eligible" | "not-stored" | "lookup";
  title: string;
  /** The count each share is of; null for a list without shares. */
  base: number | null;
  /** What the base counts, in words. */
  baseNoun: string;
  /** Unit of a row's count. */
  countLabel: string;
  /** Groups with a row above zero, "You can change these" first. */
  groups: RankedGroup[];
}

const num = (stats: Record<string, unknown>, name: string): number => {
  const v = stats[name];
  return typeof v === "number" && Number.isFinite(v) && v > 0 ? v : 0;
};

function byPrefix(stats: Record<string, unknown>, prefix: string): Map<string, number> {
  const out = new Map<string, number>();
  for (const name of Object.keys(stats)) {
    if (!name.startsWith(prefix)) continue;
    const v = num(stats, name);
    if (v > 0) out.set(name.slice(prefix.length), v);
  }
  return out;
}

function grouped(
  counts: ReadonlyMap<string, number>,
  fixable: readonly string[],
  base: number | null,
): RankedGroup[] {
  const rows = (codes: string[]): RankedRow[] =>
    codes
      .map((code) => {
        const count = counts.get(code) ?? 0;
        return {
          code,
          label: rowLabel(code),
          count,
          percent: base === null ? null : base > 0 ? Math.min(100, (count / base) * 100) : null,
          note: ROW_NOTES[code] ?? null,
        };
      })
      .filter((r) => r.count > 0)
      .sort((a, b) => b.count - a.count || a.label.localeCompare(b.label));
  const codes = [...counts.keys()];
  const groups: RankedGroup[] = [
    { kind: "fixable", rows: rows(codes.filter((c) => fixable.includes(c))) },
    { kind: "expected", rows: rows(codes.filter((c) => !fixable.includes(c))) },
  ];
  return groups.filter((g) => g.rows.length > 0);
}

/**
 * "Not eligible: why": lookups the request guard or the library kept from the
 * cache. Counts only. In report-only nothing is looked up, so the rows are
 * the store's refusals, one per page checked for storing.
 */
export function notEligibleList(stats: Record<string, unknown>, reportOnly = false): RankedList {
  const counts = new Map<string, number>();
  const add = (code: string, n: number) => counts.set(code, (counts.get(code) ?? 0) + n);
  for (const [code, n] of byPrefix(stats, "daemon_html_fallthrough_")) {
    if (REASON_GROUPS.notEligible.defect.includes(code as "mode")) continue;
    if (REQUEST_SIDE.has(code)) add(code === "auth_request" ? "auth" : code, n);
  }
  for (const code of LOOKUP_COUNTED) add(code, num(stats, `daemon_html_refused_${code}`));
  for (const [code, n] of [...counts]) if (n <= 0) counts.delete(code);
  return {
    id: "not-eligible",
    title: "Not eligible: why",
    base: null,
    baseNoun: "",
    countLabel: reportOnly ? "Pages" : "Lookups",
    groups: grouped(counts, REASON_GROUPS.notEligible.fixable, null),
  };
}

/**
 * Responses to a request that is not a GET, which the store refused
 * (daemon_html_refused_method): pages checked for storing. A HEAD is looked
 * up; any other method never is, so those are not in the lookup counts.
 */
export function notGetPages(stats: Record<string, unknown>): number {
  return num(stats, "daemon_html_refused_method");
}

/** "Looked up, not served: why": lookups that found nothing to serve, as shares of all of them. */
export function lookupMissList(stats: Record<string, unknown>): RankedList {
  const counts = new Map<string, number>();
  for (const [code, n] of byPrefix(stats, "daemon_html_fallthrough_")) if (!REQUEST_SIDE.has(code)) counts.set(code, n);
  const base = [...counts.values()].reduce((s, n) => s + n, 0);
  return {
    id: "lookup",
    title: "Looked up, not served: why",
    base,
    baseNoun: "lookups that found nothing to serve",
    countLabel: "Lookups",
    // Every row is expected: the cache had no usable copy; nothing to change.
    groups: grouped(counts, [], base),
  };
}

/** The store-side refusals, by code: the response refusals the store judged (not the request's). */
function storeRefusals(stats: Record<string, unknown>): Map<string, number> {
  const all = byPrefix(stats, "daemon_html_refused_");
  const split = all.has("no_lifetime_absent") || all.has("no_lifetime_no_cache");
  const out = new Map<string, number>();
  for (const [code, n] of all) {
    if (REQUEST_SIDE.has(code) || ENGINE_ONLY.includes(code)) continue;
    out.set(code, n);
  }
  // A module that does not split no_lifetime: its count stays in the
  // response part, but never as one row (its two halves differ).
  if (!split && all.has("no_lifetime")) out.set("", all.get("no_lifetime") ?? 0);
  return out;
}

export type StorePartKey = "stored" | "request" | "response" | "unwritten";

export interface StorePart {
  key: StorePartKey;
  label: string;
  cls: string;
  count: number;
  note: string | null;
}

/**
 * "Not stored: why" opens with its base in four parts: pages checked for
 * storing (daemon_html_evaluated) = stored + refused for the request +
 * refused by the response + storable but not written. In report-only the
 * first part is what would be stored.
 */
export function storeParts(stats: Record<string, unknown>, reportOnly: boolean): { base: number; parts: StorePart[] } {
  const evaluated = num(stats, "daemon_html_evaluated");
  const refused = Math.min(num(stats, "daemon_html_refused"), evaluated);
  const first = Math.min(num(stats, reportOnly ? "daemon_html_would_store" : "daemon_html_stored"), Math.max(0, evaluated - refused));
  const response = Math.min([...storeRefusals(stats).values()].reduce((s, n) => s + n, 0), refused);
  const parts: StorePart[] = [
    { key: "stored", label: reportOnly ? "Would be stored" : "Stored", cls: "part-1", count: first, note: null },
    {
      key: "request",
      label: "The request was not eligible",
      cls: "part-3",
      count: refused - response,
      note: "see 'Not eligible: why'",
    },
    { key: "response", label: "Refused by the response", cls: "part-2", count: response, note: null },
    {
      key: "unwritten",
      // In report-only the remainder is the responses the optimizer library
      // rejected as a malformed call (daemon_html_classify_failed).
      label: reportOnly ? "Rejected by the optimizer library as a malformed call" : "Could be stored, not written",
      cls: "part-4",
      count: Math.max(0, evaluated - refused - first),
      note: null,
    },
  ];
  return { base: evaluated, parts: parts.filter((p) => p.key !== "unwritten" || p.count > 0) };
}

/** "Not stored: why": the response refusals, as shares of the pages checked for storing. */
export function notStoredList(stats: Record<string, unknown>): RankedList {
  const counts = storeRefusals(stats);
  counts.delete("");
  const base = num(stats, "daemon_html_evaluated");
  return {
    id: "not-stored",
    title: "Not stored: why",
    base,
    baseNoun: "pages checked for storing",
    countLabel: "Pages",
    groups: grouped(counts, REASON_GROUPS.notStored.fixable, base),
  };
}

/**
 * The largest row of every "You can change these" group, over all lists;
 * null when none has a count. Outside the serve scope is left out: the scope
 * is the operator's choice. A tie goes to the earlier list.
 */
export function topFix(lists: readonly RankedList[]): { list: RankedList; row: RankedRow } | null {
  let best: { list: RankedList; row: RankedRow } | null = null;
  for (const list of lists) {
    for (const g of list.groups) {
      if (g.kind !== "fixable") continue;
      for (const row of g.rows) {
        if (NOT_A_FIX.includes(row.code)) continue;
        if (best === null || row.count > best.row.count) best = { list, row };
      }
    }
  }
  return best;
}

/** A share in words, or a dash with nothing to divide by. */
export function shareText(s: Share): string {
  return formatShare(s.percent);
}

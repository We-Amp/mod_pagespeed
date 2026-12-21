// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.

import { existsSync, readFileSync } from "node:fs";
import { describe, expect, it } from "vitest";
import type { LatencySample } from "./html-cache-latency";
import {
  OUTCOME_TEXT,
  REASON_GROUPS,
  classRows,
  hitRate,
  lookupMissList,
  notEligibleList,
  notGetPages,
  notStoredList,
  outcomeCounts,
  outcomeParts,
  outcomeTotal,
  storeParts,
  topFix,
} from "./html-cache-outcomes";

/** A distribution of `n` samples in one bucket. */
const at = (n: number, start = 5_000): LatencySample => ({ buckets: n > 0 ? [{ start, limit: start + 100, count: n }] : [], min: null, max: null });

function samples(counts: Record<string, number>): Map<string, LatencySample> {
  return new Map(Object.entries(counts).map(([k, n]) => [`daemon_html_latency_${k}_us`, at(n)]));
}

// A sanitized fixture in the shape of a live read: two classes, a class split that adds up.
const SIX = {
  served_agent: 80,
  served_browser: 185,
  miss_agent: 60,
  miss_browser: 125,
  ineligible: 225,
  uncached: 15,
  ineligible_agent: 90,
  ineligible_browser: 135,
  uncached_agent: 5,
  uncached_browser: 10,
};

describe("outcomes from the six HTML histograms", () => {
  it("are four parts of one whole; hit rate is served over looked up, overall and per class", () => {
    const c = outcomeCounts(samples(SIX));
    const parts = outcomeParts(c);
    expect(parts.map((p) => [p.key, p.count])).toEqual([
      ["served", 265],
      ["miss", 185],
      ["ineligible", 225],
      ["uncached", 15],
    ]);
    expect(parts.reduce((s, p) => s + p.count, 0)).toBe(outcomeTotal(c));
    expect(hitRate(c)).toEqual({ part: 265, whole: 450, percent: (265 / 450) * 100 });
    const [agents, others] = classRows(c);
    expect(agents.hit.part).toBe(80);
    expect(agents.hit.whole).toBe(140);
    expect(others.hit.whole).toBe(310);
    expect([agents.ineligible, agents.uncached, others.ineligible, others.uncached]).toEqual([90, 5, 135, 10]);
    // H1b = H2 x H3: served over the whole is eligible-share times hit rate.
    const h2 = (265 + 185) / outcomeTotal(c);
    expect((hitRate(c).percent! / 100) * h2).toBeCloseTo(265 / outcomeTotal(c), 12);
  });

  it("Markdown answers change no part of the whole", () => {
    const without = outcomeParts(outcomeCounts(samples(SIX)));
    const withMarkdown = outcomeCounts(samples({ ...SIX, markdown_served: 7 }));
    expect(outcomeParts(withMarkdown)).toEqual(without);
    expect(withMarkdown.markdown).toBe(7);
  });

  it("a class split that is absent or does not add up shows the totals only", () => {
    const { ineligible_agent, ineligible_browser, uncached_agent, uncached_browser, ...totals } = SIX;
    void [ineligible_agent, ineligible_browser, uncached_agent, uncached_browser];
    expect(outcomeCounts(samples(totals)).split).toBeNull();
    // A torn read: the twin a page or two off its total still agrees (max(2, 1%)); further off, not.
    expect(outcomeCounts(samples({ ...SIX, ineligible_agent: SIX.ineligible_agent + 2 })).split).not.toBeNull();
    expect(outcomeCounts(samples({ ...SIX, uncached_browser: SIX.uncached_browser - 2 })).split).not.toBeNull();
    expect(outcomeCounts(samples({ ...SIX, ineligible_agent: SIX.ineligible_agent + 3 + Math.floor(SIX.ineligible * 0.01) })).split).toBeNull();
    expect(classRows(outcomeCounts(samples(totals)))[0].ineligible).toBeNull();
  });
});

describe("reason lists", () => {
  const STATS = {
    daemon_html_evaluated: 1_000,
    daemon_html_refused: 700,
    daemon_html_stored: 250,
    daemon_html_refused_cookie_request: 900, // counted at the store and at every lookup
    daemon_html_refused_method: 100,
    daemon_html_refused_private: 50,
    daemon_html_refused_no_lifetime: 90,
    daemon_html_refused_no_lifetime_absent: 60,
    daemon_html_refused_no_lifetime_no_cache: 30,
    daemon_html_refused_vary: 20,
    daemon_html_refused_budget: 3,
    daemon_html_fallthrough_absent: 300,
    daemon_html_fallthrough_stale: 100,
    daemon_html_fallthrough_scope: 40,
    daemon_html_fallthrough_conditional: 12,
    daemon_html_fallthrough_auth_request: 2,
    daemon_html_refused_auth: 3,
  };

  it("not stored: four parts that sum to the pages checked for storing", () => {
    const { base, parts } = storeParts(STATS, false);
    expect(base).toBe(1_000);
    expect(parts.map((p) => [p.key, p.count])).toEqual([
      ["stored", 250],
      ["request", 540],
      ["response", 160],
      ["unwritten", 50],
    ]);
    expect(parts.reduce((s, p) => s + p.count, 0)).toBe(base);
  });

  it("not stored: rows are the response's refusals, with shares of the base; no_lifetime is never one row", () => {
    const list = notStoredList(STATS);
    const rows = list.groups.flatMap((g) => g.rows);
    expect(rows.map((r) => r.code).sort()).toEqual(["no_lifetime_absent", "no_lifetime_no_cache", "private", "vary"]);
    expect(rows.find((r) => r.code === "private")!.percent).toBe(5);
    expect(list.groups[0].kind).toBe("fixable");
    expect(list.groups[0].rows.map((r) => r.label)).toEqual(["No caching header"]);
    // An old module without the two parts: no row, the count stays in the part.
    const old = { ...STATS, daemon_html_refused_no_lifetime_absent: 0, daemon_html_refused_no_lifetime_no_cache: 0 };
    expect(notStoredList(old).groups.flatMap((g) => g.rows).map((r) => r.code)).not.toContain("no_lifetime");
    expect(storeParts(old, false).parts.find((p) => p.key === "response")!.count).toBe(160);
  });

  it("not eligible: counts per lookup, no shares; the guard's and the library's counts add per code", () => {
    const list = notEligibleList(STATS);
    expect(list.base).toBeNull();
    const rows = list.groups.flatMap((g) => g.rows);
    expect(rows.every((r) => r.percent === null)).toBe(true);
    expect(rows.find((r) => r.code === "auth")!.count).toBe(5);
    expect(rows.map((r) => r.code)).not.toContain("auth_request");
    expect(rows.find((r) => r.code === "cookie_request")!.note).toBe("The decision log names the cookie.");
    expect(list.groups[0]).toMatchObject({ kind: "fixable", rows: [{ code: "scope", count: 40 }] });
  });

  it("the mode counter is a defect, not a reason: in no list, never the top reason", () => {
    const withMode = { ...STATS, daemon_html_fallthrough_mode: 50_000 };
    const rows = [notEligibleList(withMode), notStoredList(withMode), lookupMissList(withMode)].flatMap((l) => l.groups.flatMap((g) => g.rows));
    expect(rows.map((r) => r.code)).not.toContain("mode");
    expect(topFix([notEligibleList(withMode), notStoredList(withMode)])?.row.code).not.toBe("mode");
  });

  it("not a GET: the store's refusal is pages, apart from the list; the library's lookups have no 'Not looked up' line", () => {
    expect(notGetPages(STATS)).toBe(100);
    // daemon_html_refused_method is no lookup row.
    expect(notEligibleList(STATS).groups.flatMap((g) => g.rows).map((r) => r.code)).not.toContain("method");
    const library = { ...STATS, daemon_html_fallthrough_method: 7 };
    const row = notEligibleList(library).groups.flatMap((g) => g.rows).find((r) => r.code === "method")!;
    expect(row).toMatchObject({ label: "Not a GET", count: 7, note: null });
  });

  it("report-only: the not-eligible rows are pages, not lookups", () => {
    expect(notEligibleList(STATS, true).countLabel).toBe("Pages");
    expect(notEligibleList(STATS).countLabel).toBe("Lookups");
  });

  it("looked up, not served: every row is expected, as a share of the lookups that found nothing", () => {
    const list = lookupMissList(STATS);
    expect(list.base).toBe(400);
    expect(list.groups.map((g) => g.kind)).toEqual(["expected"]);
    expect(list.groups[0].rows.map((r) => [r.code, r.percent])).toEqual([
      ["absent", 75],
      ["stale", 25],
    ]);
  });

  it("the top reason to fix is the largest fixable row of any list, never the serve scope, else none", () => {
    // Outside the serve scope (40) is the operator's choice: the store's 60 pages with no caching header win.
    expect(topFix([notEligibleList(STATS), notStoredList(STATS)])?.row.code).toBe("no_lifetime_absent");
    // A large fixable reason of a later list beats a small one of the first.
    const big = { ...STATS, daemon_html_fallthrough_rule_off: 3, daemon_html_refused_no_lifetime_absent: 10_000 };
    expect(topFix([notEligibleList(big), notStoredList(big)])?.row).toMatchObject({ code: "no_lifetime_absent", count: 10_000 });
    const small = { ...STATS, daemon_html_fallthrough_rule_off: 500 };
    expect(topFix([notEligibleList(small), notStoredList(small)])?.row).toMatchObject({ code: "rule_off", count: 500 });
    // Only the scope fixable: no top reason.
    const scopeOnly = { daemon_html_fallthrough_scope: 40_000 };
    expect(topFix([notEligibleList(scopeOnly), notStoredList(scopeOnly), lookupMissList(scopeOnly)])).toBeNull();
    const none = { daemon_html_evaluated: 10, daemon_html_refused: 2, daemon_html_refused_private: 2 };
    expect(topFix([notEligibleList(none), notStoredList(none), lookupMissList(none)])).toBeNull();
  });

  it("report-only: the first part is what would be stored; the remainder is what the library rejected", () => {
    const ro = { daemon_html_evaluated: 100, daemon_html_refused: 60, daemon_html_would_store: 40, daemon_html_refused_vary: 10 };
    expect(storeParts(ro, true).parts.map((p) => [p.label, p.count])).toEqual([
      ["Would be stored", 40],
      ["The request was not eligible", 50],
      ["Refused by the response", 10],
    ]);
    const rejected = { ...ro, daemon_html_would_store: 37, daemon_html_classify_failed: 3 };
    expect(storeParts(rejected, true).parts.at(-1)).toMatchObject({ label: "Rejected by the optimizer library as a malformed call", count: 3 });
    expect(storeParts({ ...rejected, daemon_html_stored: 37 }, false).parts.at(-1)).toMatchObject({ label: "Could be stored, not written", count: 3 });
  });

  // The module's lists, read from its source in this tree; skipped where the
  // console is tested without it, as the serve-gap drift test is.
  const LATENCY_CC = new URL("../../../../../../pagespeed/system/daemon_html_latency.cc", import.meta.url);
  const STATS_CC = new URL("../../../../../../net/instaweb/rewriter/rewrite_stats.cc", import.meta.url);
  it.skipIf(!existsSync(LATENCY_CC) || !existsSync(STATS_CC))("every code of the module's request group and store reasons has a group", () => {
    const latency = readFileSync(LATENCY_CC, "utf8");
    const requestGroup = [...latency.matchAll(/\{"(\w+)", kIneligible\}/g)].map((m) => m[1]);
    const stats = readFileSync(STATS_CC, "utf8");
    const refused = /kDaemonHtmlRefusedReasons\[\] = \{([\s\S]*?)nullptr/.exec(stats)![1];
    const storeReasons = [...refused.matchAll(/"(\w+)"/g)].map((m) => m[1]);
    expect(requestGroup.length).toBeGreaterThan(10);
    expect(storeReasons.length).toBeGreaterThan(10);
    const grouped = new Set<string>([
      ...REASON_GROUPS.notEligible.expected,
      ...REASON_GROUPS.notEligible.fixable,
      ...REASON_GROUPS.notEligible.defect,
      ...REASON_GROUPS.notStored.expected,
      ...REASON_GROUPS.notStored.fixable,
      // Two halves shown in its place.
      "no_lifetime",
    ]);
    expect(requestGroup.filter((c) => !grouped.has(c))).toEqual([]);
    expect(storeReasons.filter((c) => !grouped.has(c))).toEqual([]);
  });
});

describe("freshChanged", () => {
  it("names what the counter counts, and says so plainly when it equals the capped count", () => {
    expect(OUTCOME_TEXT.freshChanged("12", false)).toBe(
      "Stored again with another body inside the origin's own lifetime: 12. The origin sent a different page before the lifetime it declared had run out.",
    );
    expect(OUTCOME_TEXT.freshChanged("1,205", true)).toBe(
      "Stored again with another body inside the origin's own lifetime: 1,205, as many as the pages older than the maximum age, so most likely those: fetched again once the maximum age expired them, the origin sent another body. Without the maximum age the older copy would have been served until the origin's lifetime ran out.",
    );
  });
});

describe("reason rows in words", () => {
  it("names every reason the module counts, never by its bare code", async () => {
    const { STAT_DESCRIPTIONS } = await import("$lib/data/stat-descriptions");
    const { rowLabel } = await import("./html-cache-outcomes");
    const codes = Object.keys(STAT_DESCRIPTIONS)
      .map((name) => name.match(/^daemon_html_(?:refused|fallthrough)_(\w+)$/)?.[1])
      .filter((code): code is string => code !== undefined);
    expect(codes.length).toBeGreaterThan(30);
    expect(codes.filter((code) => rowLabel(code) === code)).toEqual([]);
  });
});

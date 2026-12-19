// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.

import { existsSync, readFileSync } from "node:fs";
import { describe, expect, it } from "vitest";
import type { LatencySample } from "./html-cache-latency";
import {
  REASON_GROUPS,
  classRows,
  hitRate,
  lookupMissList,
  notEligibleList,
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
    expect(outcomeCounts(samples({ ...SIX, ineligible_agent: 1 })).split).toBeNull();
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

  it("not stored: four parts that sum to the pages fetched from the origin", () => {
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

  it("looked up, not served: every row is expected, as a share of the lookups that found nothing", () => {
    const list = lookupMissList(STATS);
    expect(list.base).toBe(400);
    expect(list.groups.map((g) => g.kind)).toEqual(["expected"]);
    expect(list.groups[0].rows.map((r) => [r.code, r.percent])).toEqual([
      ["absent", 75],
      ["stale", 25],
    ]);
  });

  it("the top reason to fix is the first fixable row, else none", () => {
    expect(topFix([notEligibleList(STATS), notStoredList(STATS)])?.row.code).toBe("scope");
    const none = { daemon_html_evaluated: 10, daemon_html_refused: 2, daemon_html_refused_private: 2 };
    expect(topFix([notEligibleList(none), notStoredList(none), lookupMissList(none)])).toBeNull();
  });

  it("report-only: the first part is what would be stored", () => {
    const ro = { daemon_html_evaluated: 100, daemon_html_refused: 60, daemon_html_would_store: 40, daemon_html_refused_vary: 10 };
    expect(storeParts(ro, true).parts.map((p) => [p.label, p.count])).toEqual([
      ["Would be stored", 40],
      ["The request was not eligible", 50],
      ["Refused by the response", 10],
    ]);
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
      ...REASON_GROUPS.notStored.expected,
      ...REASON_GROUPS.notStored.fixable,
      // Two halves shown in its place.
      "no_lifetime",
    ]);
    expect(requestGroup.filter((c) => !grouped.has(c))).toEqual([]);
    expect(storeReasons.filter((c) => !grouped.has(c))).toEqual([]);
  });
});

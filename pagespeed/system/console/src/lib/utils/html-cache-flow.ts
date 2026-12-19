// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.

/**
 * "How an HTML page is answered": the HTML cache page's flow of HTML pages,
 * from the counts of the six HTML latency histograms (one read).
 *
 * What it says follows the module's request path. The HTML cache decides one
 * of four outcomes. A page served from the cache is the stored copy of the
 * origin's page, handed to the module's response chain at the rewriter's
 * input, so the origin is not asked; every other page comes from the origin.
 * Either way the module rewrites the page and the web server compresses and
 * sends it. Each time runs from the request's arrival to the rewritten page,
 * so it includes the rewrite on both paths; a stored copy saves only the wait
 * for the origin. Markdown answers are sent as stored and are not in it.
 */

import { formatCount, formatShare, formatShares } from "./format";
import { BAND_COUNT_MIN, BAND_SHARE_MIN, LATENCY_HISTOGRAMS as H, shareUnder, type LatencySamples, type LatencyShare } from "./html-cache-latency";
import { OUTCOME_PARTS, outcomeParts, outcomeTotal, type OutcomeCounts, type OutcomeKey } from "./html-cache-outcomes";
import type { FlowSpec } from "./flow-layout";

export const FLOW_TEXT = {
  heading: "How an HTML page is answered",
  heads: ["HTML pages answered", "What the HTML cache decided", "Page comes from", "Rewritten and sent"],
  storedCopy: "The stored copy",
  storedCopyNote: "of the origin's page; the origin is not asked",
  origin: "The origin",
  stage: "Rewritten by the module, then compressed and sent",
  pages: (n: number) => `${formatCount(n)} pages`,
  rewriteNote: "Times include the module's rewrite on both paths. A stored copy saves the wait for the origin, not the rewrite.",
  storedLine: (n: number) => `${formatCount(n)} pages were stored for next time (a page is stored again when its copy expires).`,
  timingHeading: "Request in to rewritten page out",
  fromStored: "From the stored copy",
  fromOrigin: "From the origin",
  readAsText: "Read as text",
} as const;

/** From this count up a label puts the count on a line of its own, so nine digits fit the narrowest flow. */
export const FLOW_LONG_COUNT = 100_000_000;

/** A node's first label lines: "name: count", or the name and the count on two lines for a long count. */
function countLines(name: string, n: number): string[] {
  return n >= FLOW_LONG_COUNT ? [`${name}:`, formatCount(n)] : [`${name}: ${formatCount(n)}`];
}

/**
 * The shares of the four outcomes and of the two sources, each set rounded
 * together so its labels sum to 100%.
 */
export function flowShares(c: OutcomeCounts): { part: Map<OutcomeKey, string>; copy: string; origin: string } {
  const parts = outcomeParts(c);
  const shares = formatShares(parts.map((p) => p.count));
  const served = parts.find((p) => p.key === "served")?.count ?? 0;
  const [copy, origin] = formatShares([served, outcomeTotal(c) - served]);
  return { part: new Map(parts.map((p, i) => [p.key, shares[i]])), copy, origin };
}

/** The flow of `c`: four outcomes, where the page comes from, and the one stage every page goes through. */
export function htmlFlowSpec(c: OutcomeCounts): FlowSpec {
  const parts = outcomeParts(c);
  const total = outcomeTotal(c);
  const count = (k: OutcomeKey) => parts.find((p) => p.key === k)?.count ?? 0;
  const shares = flowShares(c);
  const pct = (k: OutcomeKey) => shares.part.get(k) ?? "—";
  const served = count("served");
  const fromOrigin = total - served;
  const [h0, h1, h2, h3] = FLOW_TEXT.heads;
  const title = (name: string, n: number, share: string) => `${name}: ${formatCount(n)} pages (${share})`;
  return {
    streams: parts.map((p) => ({ key: p.key, value: p.count })),
    cols: [
      { head: h0, x: 0, w: 0.12 },
      { head: h1, x: 0.19, w: 0.22 },
      { head: h2, x: 0.48, w: 0.24 },
      { head: h3, x: 0.79, w: 0.21 },
    ],
    nodes: [
      { id: "all", col: 0, lines: [formatCount(total)] },
      ...parts.map((p) => ({ id: p.key, col: 1, lines: [p.label, `${formatCount(p.count)} · ${pct(p.key)}`] })),
      { id: "copy", col: 2, lines: [...countLines(FLOW_TEXT.storedCopy, served), "of the origin's page;", "the origin is not asked"] },
      { id: "origin", col: 2, lines: countLines(FLOW_TEXT.origin, fromOrigin) },
      { id: "rewrite", col: 3, lines: ["Rewritten by the module,", "then compressed and sent", FLOW_TEXT.pages(total)] },
    ],
    links: [
      ...parts.map((p) => ({ from: "all", to: p.key, streams: [p.key], cls: p.cls, title: title(p.label, p.count, pct(p.key)) })),
      { from: "served", to: "copy", streams: ["served"], cls: "part-1", title: title(FLOW_TEXT.storedCopy, served, shares.copy) },
      ...parts
        .filter((p) => p.key !== "served")
        .map((p) => ({ from: p.key, to: "origin", streams: [p.key], cls: p.cls, title: title(`${p.label}, from the origin`, p.count, pct(p.key)) })),
      { from: "copy", to: "rewrite", streams: ["served"], cls: "part-1", title: title(FLOW_TEXT.storedCopy, served, shares.copy) },
      {
        from: "origin",
        to: "rewrite",
        streams: ["miss", "ineligible", "uncached"],
        cls: "part-origin",
        title: title(FLOW_TEXT.origin, fromOrigin, shares.origin),
      },
    ],
  };
}

/** "Page comes from" in two parts, for the bar form. */
export function pageSourceParts(c: OutcomeCounts): { key: string; label: string; note: string | null; count: number; cls: string }[] {
  const served = c.servedAgent + c.servedOther;
  return [
    { key: "copy", label: FLOW_TEXT.storedCopy, note: FLOW_TEXT.storedCopyNote, count: served, cls: "part-1" },
    { key: "origin", label: FLOW_TEXT.origin, note: null, count: outcomeTotal(c) - served, cls: "part-origin" },
  ];
}

export interface TimingRow {
  key: OutcomeKey;
  label: string;
  /** Under the "From the origin" group head. */
  fromOrigin: boolean;
  under10: LatencyShare;
  under100: LatencyShare;
  pages: number;
}

/**
 * One row per path, each from its own histograms: the stored copy, then the
 * three outcomes that come from the origin. Never one merged origin row: the
 * three hold different pages.
 */
export function timingRows(samples: LatencySamples): TimingRow[] {
  const of: Record<OutcomeKey, (keyof typeof H)[]> = {
    served: ["servedAgent", "servedOther"],
    miss: ["missAgent", "missOther"],
    ineligible: ["ineligible"],
    uncached: ["uncached"],
  };
  return OUTCOME_PARTS.map((p) => {
    const list = of[p.key].map((k) => samples.get(H[k]));
    const under10 = shareUnder(list, 10_000);
    return {
      key: p.key,
      label: p.key === "served" ? FLOW_TEXT.fromStored : p.label,
      fromOrigin: p.key !== "served",
      under10,
      under100: shareUnder(list, 100_000),
      pages: under10.whole,
    };
  });
}

/** A timing cell: the share from BAND_SHARE_MIN pages, the count below it, a dash under BAND_COUNT_MIN. */
export function timingCell(s: LatencyShare): string {
  if (s.whole < BAND_COUNT_MIN) return "—";
  return s.whole >= BAND_SHARE_MIN ? formatShare(s.percent) : formatCount(s.part);
}

/** The flow as text: one line per part, then the timing rows. `window` is the figures' time base ("since …"). */
export function flowTextLines(c: OutcomeCounts, samples: LatencySamples, window: string): string[] {
  const total = outcomeTotal(c);
  const parts = outcomeParts(c);
  const served = c.servedAgent + c.servedOther;
  const shares = flowShares(c);
  const rows = timingRows(samples);
  const times = (r: TimingRow) =>
    r.pages < BAND_COUNT_MIN
      ? `too few pages (${formatCount(r.pages)})`
      : r.pages < BAND_SHARE_MIN
        ? `${formatCount(r.under10.part)} of ${formatCount(r.pages)} pages under 10 ms, ${formatCount(r.under100.part)} under 100 ms`
        : `${formatShare(r.under10.percent)} under 10 ms, ${formatShare(r.under100.percent)} under 100 ms`;
  const origin = rows.filter((r) => r.fromOrigin);
  return [
    `${formatCount(total)} HTML pages answered ${window}.`,
    ...parts.map((p) => `${p.label}: ${FLOW_TEXT.pages(p.count)} (${shares.part.get(p.key) ?? "—"}). ${p.legend}`),
    `Page comes from the stored copy of the origin's page: ${formatCount(served)}; the origin is not asked. From the origin: ${formatCount(total - served)}.`,
    `${FLOW_TEXT.stage}: ${FLOW_TEXT.pages(total)}.`,
    `${FLOW_TEXT.timingHeading}. ${FLOW_TEXT.fromStored}: ${times(rows[0])}.`,
    `${FLOW_TEXT.fromOrigin}. ${origin.map((r) => `${r.label}: ${times(r)}.`).join(" ")}`,
  ];
}

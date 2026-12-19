// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.

import { describe, expect, it } from "vitest";
import { FLOW_UNIT, flowLayout } from "./flow-layout";
import type { LatencySample } from "./html-cache-latency";
import { FLOW_LONG_COUNT, FLOW_TEXT, flowShares, flowTextLines, htmlFlowSpec, pageSourceParts, timingCell, timingRows } from "./html-cache-flow";
import { outcomeCounts } from "./html-cache-outcomes";

/** Pages at 5 ms, at 50 ms and at 150 ms. */
const three = (fast: number, mid = 0, slow = 0): LatencySample => ({
  buckets: [
    { start: 5_000, limit: 5_100, count: fast },
    { start: 50_000, limit: 51_000, count: mid },
    { start: 150_000, limit: 160_000, count: slow },
  ].filter((b) => b.count > 0),
  min: null,
  max: null,
});

const name = (k: string) => `daemon_html_latency_${k}_us`;

// A sanitized fixture in the shape of a busy server's read.
const SAMPLES = new Map<string, LatencySample>([
  [name("served_agent"), three(10_795, 1_632, 125)],
  [name("served_browser"), three(12_040, 1_820, 140)],
  [name("miss_agent"), three(5_520, 560, 1_920)],
  [name("miss_browser"), three(7_285, 739, 2_534)],
  [name("ineligible"), three(12_164, 1_351, 9_010)],
  [name("uncached"), three(693, 314, 567)],
  [name("ineligible_agent"), three(9_525)],
  [name("ineligible_browser"), three(13_000)],
  [name("uncached_agent"), three(574)],
  [name("uncached_browser"), three(1_000)],
  [name("markdown_served"), three(1)],
]);
const COUNTS = outcomeCounts(SAMPLES);

describe("the flow of HTML pages", () => {
  const spec = htmlFlowSpec(COUNTS);
  const lines = (id: string) => spec.nodes.find((n) => n.id === id)?.lines;

  it("has four columns with four heads", () => {
    expect(spec.cols.map((c) => c.head)).toEqual(["HTML pages answered", "What the HTML cache decided", "Page comes from", "Rewritten and sent"]);
  });

  it("names the whole, the four outcomes with counts and shares, where the page comes from, and the one stage", () => {
    expect(lines("all")).toEqual(["69,209"]);
    expect(lines("served")).toEqual(["Served from the cache", "26,552 · 38%"]);
    expect(lines("miss")).toEqual(["Looked up, not served", "18,558 · 27%"]);
    expect(lines("ineligible")).toEqual(["Not eligible", "22,525 · 33%"]);
    expect(lines("uncached")).toEqual(["Not looked up", "1,574 · 2%"]);
    expect(lines("copy")).toEqual(["The stored copy: 26,552", "of the origin's page;", "the origin is not asked"]);
    expect(lines("origin")).toEqual(["The origin: 42,657"]);
    expect(lines("rewrite")).toEqual(["Rewritten by the module,", "then compressed and sent", "69,209 pages"]);
  });

  it("feeds the origin from its three outcomes, and both paths into the one stage", () => {
    expect(spec.links.filter((l) => l.to === "origin").map((l) => l.from)).toEqual(["miss", "ineligible", "uncached"]);
    expect(spec.links.filter((l) => l.to === "rewrite").map((l) => l.from)).toEqual(["copy", "origin"]);
    // The outcomes in the parts' order: solid, hatch, fine hatch, outline in forced colours.
    expect(spec.links.filter((l) => l.from === "all").map((l) => l.cls)).toEqual(["part-1", "part-2", "part-3", "part-4"]);
  });

  it("draws every column as the whole, and the stage's two inflows as wide as the outcomes they carry", () => {
    const layout = flowLayout(spec, 1000);
    const into = (to: string) => layout.ribbons.filter((r) => r.to === to).reduce((s, r) => s + r.width, 0);
    const from = (f: string) => layout.ribbons.filter((r) => r.from === f).reduce((s, r) => s + r.width, 0);
    expect(from("all")).toBeCloseTo(FLOW_UNIT, 9);
    expect(into("rewrite")).toBeCloseTo(FLOW_UNIT, 9);
    expect(into("origin")).toBeCloseTo(from("origin"), 9);
  });

  it("rounds the four shares together, so they sum to 100%", () => {
    // One by one these round to 34% + 22% + 30% + 15% = 101%.
    const c = outcomeCounts(
      new Map([
        [name("served_agent"), three(26_552)],
        [name("miss_agent"), three(17_000)],
        [name("ineligible"), three(23_300)],
        [name("uncached"), three(11_400)],
      ]),
    );
    const shares = [...flowShares(c).part.values()];
    expect(shares).toEqual(["34%", "22%", "30%", "14%"]);
    const labels = htmlFlowSpec(c).nodes.filter((n) => n.col === 1).map((n) => n.lines[1].split(" · ")[1]);
    expect(labels).toEqual(shares);
    expect(labels.reduce((s, x) => s + Number.parseInt(x, 10), 0)).toBe(100);
  });

  it("puts a nine-digit count on a line of its own", () => {
    const big = htmlFlowSpec({ ...COUNTS, servedAgent: COUNTS.servedAgent * 10_000, servedOther: COUNTS.servedOther * 10_000 });
    const copy = big.nodes.find((n) => n.id === "copy")?.lines;
    expect(copy?.slice(0, 2)).toEqual(["The stored copy:", "265,520,000"]);
    expect(26_552 * 10_000).toBeGreaterThanOrEqual(FLOW_LONG_COUNT);
  });

  it("in its bar form, splits the whole into the stored copy and the origin", () => {
    expect(pageSourceParts(COUNTS).map((p) => [p.label, p.count, p.cls])).toEqual([
      ["The stored copy", 26_552, "part-1"],
      ["The origin", 42_657, "part-origin"],
    ]);
  });
});

describe("request in to rewritten page out", () => {
  const rows = timingRows(SAMPLES);

  it("has the stored copy and the three origin rows, never one merged origin row", () => {
    expect(rows.map((r) => [r.label, r.fromOrigin])).toEqual([
      ["From the stored copy", false],
      ["Looked up, not served", true],
      ["Not eligible", true],
      ["Not looked up", true],
    ]);
  });

  it("gives each row its exact shares under 10 ms and under 100 ms, from its own histograms", () => {
    expect(rows.map((r) => [timingCell(r.under10), timingCell(r.under100), r.pages])).toEqual([
      ["86%", "99%", 26_552],
      ["69%", "76%", 18_558],
      ["54%", "60%", 22_525],
      ["44%", "64%", 1_574],
    ]);
  });

  it("shows a count below 100 pages and a dash below 20", () => {
    expect(timingCell({ part: 40, whole: 50, percent: 80 })).toBe("40");
    expect(timingCell({ part: 9, whole: 19, percent: 47 })).toBe("—");
  });
});

describe("the flow as text", () => {
  it("is one line per part, then the timing rows", () => {
    expect(flowTextLines(COUNTS, SAMPLES, "since the web server started")).toEqual([
      "69,209 HTML pages answered since the web server started.",
      "Served from the cache: 26,552 pages (38%). The stored copy of the origin's page, rewritten by the module.",
      "Looked up, not served: 18,558 pages (27%). No usable stored copy, or the lookup could not run. The origin answered.",
      "Not eligible: 22,525 pages (33%). The request was not eligible for the HTML cache: a cookie, a sign-in, a conditional or range request, or a URL or scope outside what the HTML cache handles.",
      "Not looked up: 1,574 pages (2%). Requests the cache never considers, for example methods other than GET or HEAD and pages on a host where the HTML cache is not set to serve.",
      "Page comes from the stored copy of the origin's page: 26,552; the origin is not asked. From the origin: 42,657.",
      "Rewritten by the module, then compressed and sent: 69,209 pages.",
      "Request in to rewritten page out. From the stored copy: 86% under 10 ms, 99% under 100 ms.",
      "From the origin. Looked up, not served: 69% under 10 ms, 76% under 100 ms. Not eligible: 54% under 10 ms, 60% under 100 ms. Not looked up: 44% under 10 ms, 64% under 100 ms.",
    ]);
  });

  it("says when a row has too few pages for a share", () => {
    const few = new Map([...SAMPLES, [name("uncached"), three(10, 5)]]);
    expect(flowTextLines(outcomeCounts(few), few, "over the last few minutes").at(-1)).toContain("Not looked up: too few pages (15).");
  });

  it("claims no speed-up and no time saved", () => {
    const all = [...flowTextLines(COUNTS, SAMPLES, "since the web server started"), ...Object.values(FLOW_TEXT).filter((v) => typeof v === "string")];
    for (const line of all) expect(line).not.toMatch(/faster|speed-up|saves? \d/i);
  });
});

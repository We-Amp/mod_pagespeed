// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.

import { describe, expect, it } from "vitest";
import {
  SUMMARY_TEXT,
  deadlineText,
  filesRow,
  htmlCacheAnswered,
  htmlRow,
  htmlRowSentence,
  inPlaceAnswered,
  inPlaceRow,
  inPlaceRowSentence,
  type HtmlRowInput,
} from "./cache-answered";
import { optimizedCopyHitRate } from "./savings";

// A sanitized snapshot of a busy whole server.
const VARS: Record<string, number> = {
  daemon_html_served_html: 26_705,
  daemon_html_served_html_markdown_preference: 0,
  daemon_html_agent_class_c1: 0,
  daemon_html_agent_class_c3: 21_800,
  daemon_html_agent_class_c4: 47_406,
  daemon_html_lookup_served_agent: 8_100,
  daemon_html_lookup_served_browser: 18_452,
  daemon_html_lookup_miss_agent: 6_000,
  daemon_html_lookup_miss_browser: 12_558,
  ipro_daemon_served_css: 85,
  ipro_daemon_served_js: 8,
  ipro_daemon_served_image: 113,
  ipro_daemon_served_original_css: 10,
  ipro_daemon_served_original_js: 2,
  ipro_daemon_served_original_image: 20,
  ipro_daemon_fallthrough_css: 15,
  ipro_daemon_fallthrough_js: 1,
  ipro_daemon_fallthrough_image: 20,
  cache_hits: 67,
  cache_misses: 72,
  cache_expirations: 41,
};

const serving = (over: Partial<HtmlRowInput> = {}): HtmlRowInput => ({
  vars: VARS,
  optimizer: "in-use",
  mode: "serve-cached-html",
  wholeServer: false,
  breakerLeaf: true,
  ...over,
});

describe("What the cache answered: the HTML cache row", () => {
  it("pages served from the cache over HTML pages answered, with the hit rate from the lookup counters", () => {
    const row = htmlRow(serving());
    expect(row).toEqual({
      kind: "rate",
      percent: "38%",
      base: "26,552 of 69,206 HTML pages answered",
      lookups: "HTML cache hit rate: 59% of 45,110 pages looked up",
    });
    expect(htmlRowSentence(row)).toBe("HTML cache (experimental): 38% of HTML pages answered were served from the cache.");
  });

  it("the hit rate is computed from its own two counters, never from the cell above it", () => {
    const row = htmlRow(serving({ vars: { ...VARS, daemon_html_lookup_served_agent: 0, daemon_html_lookup_served_browser: 1, daemon_html_lookup_miss_agent: 0, daemon_html_lookup_miss_browser: 3 } }));
    expect(row.kind === "rate" && row.lookups).toBe("HTML cache hit rate: 25% of 4 pages looked up");
    // With the lookup counters at zero (class counting off), no hit-rate line.
    const none = htmlRow(serving({ vars: { ...VARS, daemon_html_lookup_served_agent: 0, daemon_html_lookup_served_browser: 0, daemon_html_lookup_miss_agent: 0, daemon_html_lookup_miss_browser: 0 } }));
    expect(none.kind === "rate" && none.lookups).toBeNull();
  });

  it("served is the hit rate's numerator: the lookup counters, not the stored-page answers", () => {
    const a = htmlCacheAnswered(VARS);
    expect(a.served).toBe(26_552);
    expect(a.served).toBe(a.lookups?.served);
    // Without lookup counters: the stored-page answers, less those answered as Markdown.
    const noLookups = { daemon_html_served_html: 26_705, daemon_html_served_html_markdown_preference: 705, daemon_html_agent_class_c4: 69_206 };
    expect(htmlCacheAnswered(noLookups).served).toBe(26_000);
  });

  it("a Markdown answer is left out of the base; the rate is clamped at 100%", () => {
    expect(htmlCacheAnswered({ ...VARS, daemon_markdown_served: 206 }).base).toBe(69_000);
    expect(htmlCacheAnswered({ daemon_markdown_served: 5, daemon_html_agent_class_c4: 3 }).base).toBe(0);
    // HEAD answers are served but not in the base.
    expect(htmlCacheAnswered({ daemon_html_served_html: 50, daemon_html_agent_class_c4: 40 }).percent).toBe(100);
  });

  it("more pages served than answered is flagged, and the row then says the pages served alone, never 100%", () => {
    const over = { daemon_html_served_html: 50, daemon_html_agent_class_c4: 40 };
    expect(htmlCacheAnswered(over).overBase).toBe(true);
    expect(htmlCacheAnswered({ daemon_html_served_html: 40, daemon_html_agent_class_c4: 40 }).overBase).toBe(false);
    expect(htmlCacheAnswered({ daemon_html_served_html: 50 }).overBase).toBe(false);
    expect(htmlRow(serving({ vars: over }))).toEqual({ kind: "count", text: "50 pages served from the cache" });
    // Under the rate threshold too: no "50 of 12".
    expect(htmlRow(serving({ vars: { daemon_html_served_html: 50, daemon_html_agent_class_c4: 12 } }))).toEqual({
      kind: "count",
      text: "50 pages served from the cache",
    });
  });

  it("the state table: each state's text takes the place of the figure", () => {
    expect(htmlRow(serving({ optimizer: "none" }))).toEqual({ kind: "absent" });
    expect(htmlRow(serving({ optimizer: "not-usable" }))).toMatchObject({ text: "Needs the optimizer, which is not connected." });
    expect(htmlRow(serving({ mode: "off", vars: { daemon_html_agent_class_c4: 100 } }))).toMatchObject({ text: "Off on this host.", muted: true });
    expect(htmlRow(serving({ mode: "off", wholeServer: true, vars: { daemon_html_agent_class_c4: 100 } }))).toMatchObject({ text: "Off." });
    expect(htmlRow(serving({ mode: "report-only", vars: { daemon_html_agent_class_c4: 100 } }))).toMatchObject({
      text: "Report only. Nothing is stored or served.",
    });
    expect(htmlRow(serving({ vars: { daemon_html_agent_class_c4: 100 } }))).toMatchObject({ text: "Set to serve, but not serving.", seeWhy: true });
    expect(htmlRow(serving({ breakerTrippedAtMs: Date.UTC(2026, 11, 15, 14, 2, 0) }))).toMatchObject({ seeWhy: true });
    expect(htmlRow(serving({ vars: { daemon_html_served_html: 7, daemon_html_agent_class_c4: 12 } }))).toEqual({
      kind: "count",
      text: "7 of 12 HTML pages answered",
    });
    // AgentClassCounters off: no base, a count only.
    expect(htmlRow(serving({ vars: { daemon_html_served_html: 26_705 } }))).toEqual({ kind: "count", text: "26,705 pages served from the cache" });
    // A server with no HTML cache at all: the row is not drawn, never 0%.
    expect(htmlRow(serving({ vars: { cache_hits: 1 }, breakerLeaf: false }))).toEqual({ kind: "absent" });
  });

  it("the whole-server console counts every host: one host serving shows the figure", () => {
    expect(htmlRow(serving({ mode: "off", wholeServer: true })).kind).toBe("rate");
  });
});

describe("What the cache answered: in-place optimization and the module's files", () => {
  it("files served from the cache counts optimized copies and stored originals; the split is printed under it", () => {
    const row = inPlaceRow(VARS, "in-use");
    expect(row).toEqual({
      kind: "rate",
      percent: "87%",
      base: "238 of 274 CSS, JavaScript and image requests by their original URL",
      split: "206 optimized (75%, 'Served optimized' on Overview and Savings), 32 as the stored original",
    });
    expect(inPlaceRowSentence(row)).toBe("In-place optimization: 87% of the file requests it handled were served from the cache.");
  });

  it("'Served optimized' is the same answer here as on Overview and Savings, with and without the per-type counters", () => {
    const untyped = { ipro_daemon_served: 300, ipro_daemon_served_original: 40, ipro_daemon_fallthrough: 60 };
    const typedServedMissing = { ...untyped, ipro_daemon_fallthrough_css: 5, ipro_daemon_fallthrough_js: 1, ipro_daemon_fallthrough_image: 4 };
    for (const vars of [VARS, untyped, typedServedMissing, {}]) {
      const a = inPlaceAnswered(vars);
      const rate = optimizedCopyHitRate(vars);
      expect(a.optimized).toBe(rate.served);
      expect(a.base).toBe(rate.total);
      expect(a.mode).toBe(rate.mode);
      expect(a.optimizedPercent === null ? null : Math.round(a.optimizedPercent)).toBe(rate.percent);
    }
    // Without the per-type counters the base is every request, and the row says so.
    expect(inPlaceRow(untyped, "in-use")).toMatchObject({ base: "340 of 400 requests of every type by their original URL" });
  });

  it("states: no optimizer, not connected, nothing served yet", () => {
    expect(inPlaceRow(VARS, "none")).toEqual({ kind: "absent" });
    expect(inPlaceRow(VARS, "not-usable")).toMatchObject({ text: "Off: the optimizer is configured but not connected." });
    expect(inPlaceRow({}, "in-use")).toMatchObject({ text: "Nothing served yet." });
  });

  it("rewritten files and their inputs: found fresh, with the expired copies found", () => {
    expect(filesRow(VARS)).toEqual({ kind: "rate", percent: "48%", base: "67 of 139 file lookups in the HTTP cache; found but expired: 41" });
    expect(filesRow({})).toEqual({ kind: "text", text: SUMMARY_TEXT.nothingLookedUp });
  });
});

describe("deadlineText", () => {
  it("says what share of optimizations missed their page's deadline, only when some did", () => {
    expect(deadlineText({})).toBeNull();
    expect(deadlineText({ rewrite_cached_output_hits: 500, rewrite_cached_output_missed_deadline: 0 })).toBeNull();
    expect(deadlineText({ rewrite_cached_output_hits: 199_000, rewrite_cached_output_missed_deadline: 1_000 })).toBe(
      "Optimizations that missed their page's deadline: 1,000 of 200,000 (0.5%). Those resources were sent as they were on that page, and the result was kept for the next request.",
    );
  });
});


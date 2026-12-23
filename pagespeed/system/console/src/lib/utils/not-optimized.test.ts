// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.

import { readFileSync } from "node:fs";
import { describe, expect, it } from "vitest";
import { ALERT_RULES, AlertTracker, RATE_ALERT_HOLD_MS, type AlertSnapshot } from "$lib/alerts";
import {
  ALREADY_GOOD,
  DUE_TO_LOAD,
  HOLDING_BACK_CANDIDATES,
  heldBackBy,
  holdingBack,
  loadFixText,
  loadSkips,
  TUNING,
  NOT_OPTIMIZED,
  reasonHref,
  reasonLogsHref,
  reasonRows,
} from "./not-optimized";
import { WARMUP_MS } from "./since";

const AT = 2_000_000_000_000;
const STEADY = AT - WARMUP_MS - 60_000;
const NAMES: string[] = JSON.parse(
  readFileSync(new URL("../../../test-fixtures/stat-names.apache-2.8.1.fixture.json", import.meta.url), "utf8"),
);

function snap(module: Record<string, number> | null, at = AT): AlertSnapshot {
  return { module, daemon: "ok", health: null, daemonStats: null, daemonStatsUnsupported: false, belowFloor: false, at };
}

describe("not-optimized reasons", () => {
  it("name only counters an Apache server reports", () => {
    // Counted since 2.14, after this capture.
    const later = ["image_rewrites_dropped_unsupported_format"];
    for (const r of [...NOT_OPTIMIZED, ...ALREADY_GOOD]) expect([...NAMES, ...later], r.counter).toContain(r.counter);
  });

  it("lists the reasons counted, in table order, and leaves out a zero or missing counter", () => {
    const vars = { process_start_ms: STEADY, css_filter_parse_failures: 3, resource_url_domain_rejections: 96, javascript_minification_failures: 0 };
    expect(reasonRows(vars, AT, NOT_OPTIMIZED)!.map((r) => [r.reason.counter, r.count])).toEqual([
      ["resource_url_domain_rejections", 96],
      ["css_filter_parse_failures", 3],
    ]);
    expect(reasonRows({ ...vars, image_rewrites_dropped_nosaving_noresize: 4 }, AT, ALREADY_GOOD)!.map((r) => r.count)).toEqual([4]);
  });

  it("lists images over the resolution limit with the option that sets it", () => {
    const vars = { process_start_ms: STEADY, image_norewrites_high_resolution: 5 };
    const rows = reasonRows(vars, AT, NOT_OPTIMIZED)!;
    expect(rows.map((r) => [r.reason.counter, r.count])).toEqual([["image_norewrites_high_resolution", 5]]);
    expect(rows[0].reason.option).toEqual(["ImageResolutionLimitBytes", "33554432"]);
    expect(rows[0].reason.fix).toContain("ImageResolutionLimitBytes");
  });

  it("SVG and ICO files ask for nothing, whether the module counts them apart or not", () => {
    const unknown = (vars: Record<string, number>, reasons = NOT_OPTIMIZED) =>
      reasonRows({ process_start_ms: STEADY, image_rewrites_dropped_mime_type_unknown: 8, ...vars }, AT, reasons)!;
    // Counted together: a note that says so, never "check your images".
    const [together] = unknown({});
    expect(together.reason).toMatchObject({ id: "image-format", note: true, fix: "SVG and ICO files count here and need nothing." });
    // Counted apart, also at 0: what is left was not recognized.
    const [apart] = unknown({ image_rewrites_dropped_unsupported_format: 0 });
    expect(apart.reason.note).toBeUndefined();
    expect(apart.reason.fix).toBe("Check that those URLs serve real, intact images.");
    expect(unknown({ image_rewrites_dropped_unsupported_format: 5 }, ALREADY_GOOD).map((r) => [r.reason.label, r.count])).toEqual([
      ["SVG or ICO file, never changed", 5],
    ]);
  });

  it("links to the log at the level the lines are written at", () => {
    const href = (id: string) => reasonLogsHref(NOT_OPTIMIZED.find((r) => r.id === id)!);
    expect(href("css-parse")).toBe("#/logs?source=module&level=warning&q=CSS%20parsing%20error");
    expect(href("js-minify")).toBe("#/logs?source=module&level=info&q=Javascript%20minification%20failed");
    expect(href("image-format")).toBe("#/logs?source=module&level=info&q=could%20not%20be%20discovered%20from%20reading%20magic%20bytes");
    expect(href("domain")).toBeNull();
    // A text that promises the log has the link.
    for (const r of NOT_OPTIMIZED) if (/\bLogs\b/.test(r.fix ?? "")) expect(reasonLogsHref(r), r.id).not.toBeNull();
  });

  it("says nothing in warm-up or without a module start", () => {
    expect(reasonRows({ process_start_ms: AT - 60_000, css_filter_parse_failures: 3 }, AT, NOT_OPTIMIZED)).toBeNull();
    expect(reasonRows({ css_filter_parse_failures: 3 }, AT, NOT_OPTIMIZED)).toBeNull();
    expect(reasonRows(null, AT, NOT_OPTIMIZED)).toBeNull();
  });
});

describe("not-optimized findings", () => {
  const rule = ALERT_RULES.find((r) => r.id === "image-work-dropped")!;
  const at = (n: number, start = STEADY, t = AT) => snap({ process_start_ms: start, [DUE_TO_LOAD]: n }, t);

  it("only image work dropped under load is a finding; the other reasons are context on Savings", () => {
    const ids = new Set(ALERT_RULES.map((r) => r.id));
    for (const r of [...NOT_OPTIMIZED, ...ALREADY_GOOD]) expect(ids.has(r.counter.replace(/_/g, "-"))).toBe(false);
    expect(rule.kind).toBe("rate");
    expect(rule.severity).toBe("warning");
    expect(rule.link).toBe("#/savings");
  });

  it("fires on a rise past warm-up; silent in warm-up, on a missing counter and without a previous sample", () => {
    expect(rule.check(at(14, STEADY, AT + 5_000), at(12), [])).toBe(true);
    expect(rule.check(at(12, STEADY, AT + 5_000), at(12), [])).toBe(false);
    expect(rule.check(at(14), null, [])).toBeUndefined();
    const warm = AT - 60_000;
    expect(rule.check(at(14, warm, AT + 5_000), at(12, warm), [])).toBeUndefined();
    expect(rule.check(snap({ process_start_ms: STEADY }, AT + 5_000), snap({ process_start_ms: STEADY }), [])).toBeUndefined();
    // One image skipped past warm-up, beside 17 rewritten: no finding, as Savings says "no change needed".
    const one = (n: number, at2 = AT) => snap({ process_start_ms: STEADY, image_rewrites_dropped_due_to_load: n, image_rewrites: 17 }, at2);
    expect(rule.check(one(1, AT + 5_000), one(0), [])).toBe(false);
  });

  it("states the rise, the count since the start, and clears after the hold so an acknowledgement re-arms", () => {
    const t = new AlertTracker();
    t.evaluate(at(12), AT);
    const out = t.evaluate(at(14, STEADY, AT + 5_000), AT + 5_000);
    expect(out.find((a) => a.id === "image-work-dropped")?.message).toBe(
      "The server was too busy to optimize 2 images since the last refresh (14 since the web server started or reloaded); those are served as they are.",
    );
    t.acknowledge("image-work-dropped");
    const later = AT + 5_000 + RATE_ALERT_HOLD_MS + 5_000;
    expect(t.evaluate(at(14, STEADY, later), later).some((a) => a.id === "image-work-dropped")).toBe(false);
    const again = later + 5_000;
    expect(t.evaluate(at(15, STEADY, again), again).some((a) => a.id === "image-work-dropped")).toBe(true);
  });
});

describe("what is holding savings back, on the Overview", () => {
  const steady = (vars: Record<string, number>) => ({ process_start_ms: STEADY, ...vars });

  it("names the largest of the safe candidates, all counted in resources, with a link to its row", () => {
    const pick = holdingBack(
      steady({ resource_url_domain_rejections: 36, css_filter_parse_failures: 5, [DUE_TO_LOAD]: 12, javascript_minification_failures: 900 }),
      AT,
    )!;
    expect(pick.reason.id).toBe("domain");
    expect(pick.text).toBe("36 resources skipped: their host is not authorized.");
    expect(reasonHref(pick.reason)).toBe("#/savings?section=holding-back&reason=domain");
    // Only reasons with a fix that is safe to recommend are candidates.
    expect(HOLDING_BACK_CANDIDATES.map((c) => c.counter)).toEqual([
      "resource_url_domain_rejections",
      "num_cache_control_not_rewritable_resources",
      "css_filter_parse_failures",
      DUE_TO_LOAD,
    ]);
    expect(holdingBack(steady({ [DUE_TO_LOAD]: 12 }), AT)!.text).toBe("12 images skipped under load.");
    expect(holdingBack(steady({ [DUE_TO_LOAD]: 12, image_rewrites: 100 }), AT)!.text).toBe(
      "12 skipped under load, 100 rewritten.",
    );
  });

  it("names images skipped under load only when they are many, and a fair share", () => {
    // The live case: 1 skipped beside 17 rewritten is no reason to change a setting.
    expect(holdingBack(steady({ [DUE_TO_LOAD]: 1, image_rewrites: 17 }), AT)).toBeNull();
    expect(holdingBack(steady({ [DUE_TO_LOAD]: 1 }), AT)).toBeNull();
    // Named where little was saved: the same reason, else another one with something to do.
    const by = (vars: Record<string, number>) => heldBackBy(steady(vars), AT)?.reason.id ?? null;
    expect(by({ resource_url_domain_rejections: 12, javascript_minification_failures: 40 })).toBe("domain");
    expect(by({ javascript_minification_failures: 2, image_norewrites_high_resolution: 5 })).toBe("resolution");
    // One file is enough, as in the list on Savings.
    expect(by({ resource_url_domain_rejections: 1 })).toBe("domain");
    // SVG and ICO files, images that could not get smaller and a rare skip under load need nothing.
    expect(by({ image_rewrites_dropped_mime_type_unknown: 26 })).toBeNull();
    expect(by({ image_rewrites_dropped_unsupported_format: 26, image_rewrites_dropped_nosaving_noresize: 9, [DUE_TO_LOAD]: 1 })).toBeNull();
    expect(by({ image_rewrites_dropped_unsupported_format: 26, image_rewrites_dropped_mime_type_unknown: 3 })).toBe("image-format");
    // Many, but a small share of a busy server's image work.
    expect(holdingBack(steady({ [DUE_TO_LOAD]: 40, image_rewrites: 10_000 }), AT)).toBeNull();
    // A smaller candidate is named when the load row is under the threshold.
    expect(holdingBack(steady({ [DUE_TO_LOAD]: 40, image_rewrites: 10_000, css_filter_parse_failures: 2 }), AT)!.reason.id).toBe("css-parse");
  });

  it("the load row's own text: the base, then the fix or that none is needed", () => {
    expect(loadSkips(steady({}))).toBeNull();
    const few = loadSkips(steady({ [DUE_TO_LOAD]: 1, image_rewrites: 17 }))!;
    expect(few).toMatchObject({ count: 1, rewritten: 17, worthChanging: false });
    expect(loadFixText(few)).toBe("1 skipped under load, 17 rewritten; no change needed.");
    const many = loadSkips(steady({ [DUE_TO_LOAD]: 12, image_rewrites: 100 }))!;
    expect(many.worthChanging).toBe(true);
    expect(loadFixText(many)).toBe(
      "12 skipped under load, 100 rewritten. Raise ImageMaxRewritesAtOnce if the server has spare CPU, or add capacity.",
    );
    expect(loadFixText(loadSkips(steady({ [DUE_TO_LOAD]: 9 }))!)).toBe("9 images skipped under load; no change needed.");
    // The edges: 10 skipped is enough at 5% of skipped plus rewritten, not under it.
    expect(loadSkips(steady({ [DUE_TO_LOAD]: 10, image_rewrites: 190 }))!.worthChanging).toBe(true);
    expect(loadSkips(steady({ [DUE_TO_LOAD]: 9, image_rewrites: 10 }))!.worthChanging).toBe(false);
    expect(loadSkips(steady({ [DUE_TO_LOAD]: 10, image_rewrites: 191 }))!.worthChanging).toBe(false);
    expect(TUNING).toEqual({ label: "Optional tuning, since the web server started or reloaded:", link: "Tune" });
  });

  it("words the not-safe count for every cause it counts, not for caching headers alone", () => {
    // The counter rises for a failed fetch, expired or uncacheable content, no-transform, a
    // sendfile header, an empty body or a body that could not be inflated.
    const pick = holdingBack(steady({ num_cache_control_not_rewritable_resources: 500, num_resource_fetch_failures: 400 }), AT)!;
    expect(pick.reason.id).toBe("not-safe");
    expect(pick.text).toBe(
      "500 skips of resources not safe to optimize (for example caching headers that do not allow storing, or a failed fetch). Counted per attempt, so one resource can count more than once.",
    );
    expect(holdingBack(steady({ num_cache_control_not_rewritable_resources: 1 }), AT)!.text).toBe(
      "1 skip of a resource not safe to optimize (for example caching headers that do not allow storing, or a failed fetch).",
    );
  });

  it("never names an HTML cache refusal: those are the safe default, counted per request", () => {
    const refusals = Object.fromEntries(NAMES.filter((n) => n.startsWith("daemon_html_refused")).map((n) => [n, 1_000_000]));
    expect(Object.keys(refusals).length).toBeGreaterThan(0);
    expect(holdingBack(steady(refusals), AT)).toBeNull();
    const pick = holdingBack(steady({ ...refusals, css_filter_parse_failures: 2 }), AT)!;
    expect(pick.text).toBe("2 stylesheets skipped: their CSS could not be parsed.");
    for (const c of HOLDING_BACK_CANDIDATES) expect(c.counter).not.toMatch(/html/);
  });

  it("says nothing while warming up, or when no candidate counts", () => {
    expect(holdingBack({ process_start_ms: AT - 60_000, resource_url_domain_rejections: 36 }, AT)).toBeNull();
    expect(holdingBack(steady({ resource_url_domain_rejections: 0 }), AT)).toBeNull();
    expect(holdingBack(null, AT)).toBeNull();
  });

  it("gives every reason its own row address", () => {
    const ids = [...NOT_OPTIMIZED, ...ALREADY_GOOD].map((r) => r.id);
    expect(new Set(ids).size).toBe(ids.length);
  });
});

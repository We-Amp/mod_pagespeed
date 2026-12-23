// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.

import { describe, expect, it, vi } from "vitest";
import { ApiError } from "$lib/api/client";
import { NetworkError } from "$lib/api/connection";
import type { DaemonHealthResponse, DaemonStatsResponse, StatsResponse } from "$lib/api/types";
import { htmlRow } from "./cache-answered";
import type { HtmlCacheBreakerView } from "./html-cache";
import {
  htmlCacheLine,
  minorCacheFigure,
  optimizerStateOf,
  responseHeaderCheck,
  setupChecklist,
  soFarText,
  MIN_OPTIMIZER_VERSION,
  availabilityText,
  countText,
  daemonAvailability,
  daemonServeSavings,
  deliveredRatio,
  deliveredTileText,
  moduleSummary,
  notIncludedIn,
  optimizerFloor,
  optimizerServes,
  optimizerStateText,
  overviewScopeLine,
  overviewVerdict,
  servedBaseText,
  servedRatio,
  serveShareJudgement,
  timeBase,
  verdictLevel,
  findingsMark,
  unusableResourcesText,
  sampleOverview,
  toSnapshot,
  unknownHealth,
  variablesOf,
  type LeadFigure,
  type ModuleSummary,
  type OverviewApi,
  type OverviewSample,
  type VerdictInput,
} from "./overview";
import { formatBytes } from "./format";
import { figure } from "./delivered";
import { TERMS } from "$lib/data/terms";

const STATS: StatsResponse = {
  variables: {
    css_filter_total_bytes_saved: 499345,
    css_filter_total_original_bytes: 1063346,
    javascript_total_bytes_saved: 12087254,
    javascript_total_original_bytes: 25498944,
    image_rewrite_total_bytes_saved: 303593,
    image_rewrite_total_original_bytes: 1116562,
    ipro_daemon_served: 3122,
    ipro_daemon_fallthrough: 8884,
    num_flushes: 3671,
    num_resource_fetch_successes: 108,
    num_resource_fetch_failures: 0,
  },
  maxlength: 60,
  timestamp: 0,
};

function api(over: Partial<OverviewApi> = {}): OverviewApi {
  return {
    getStats: async () => STATS,
    daemonHealth: async () => ({ status: "ok", ready: true, version: "2.0.41" }),
    daemonStats: async () => ({ thread_pool: { inflight: 0, size: 2 } }),
    ...over,
  };
}

const fail = (status: number, code: string) => async (): Promise<never> => {
  throw new ApiError(status, code);
};

describe("sampleOverview", () => {
  it("reads all three and stamps the time", async () => {
    const s = await sampleOverview(api(), () => 42);
    expect(s.at).toBe(42);
    expect(s.module.ok && s.health.ok && s.daemonStats.ok).toBe(true);
  });
  it("never rejects: each failure is carried in the sample", async () => {
    const s = await sampleOverview(
      api({ getStats: fail(500, "boom"), daemonHealth: fail(502, "daemon_unreachable"), daemonStats: async () => { throw "odd"; } }),
    );
    expect(s.module.ok).toBe(false);
    expect(!s.module.ok && s.module.error.message).toBe("HTTP 500: boom");
    expect(!s.daemonStats.ok && s.daemonStats.error.message).toBe("odd");
  });
});

describe("unknownHealth", () => {
  it("claims no verdict and names the time of the last answer", () => {
    expect(unknownHealth(1_800_000_000_000, () => "10:31:15")).toEqual({
      text: "Status unknown. The web server has not answered since 10:31:15",
      level: "unknown",
    });
  });
  it("says so when the server never answered", () => {
    expect(unknownHealth(null)).toEqual({ text: "Status unknown. The web server has not answered", level: "unknown" });
  });
});

describe("daemonAvailability", () => {
  it("maps the proxy's answers", () => {
    expect(daemonAvailability(new ApiError(503, "daemon_not_configured"))).toBe("not-configured");
    expect(daemonAvailability(new ApiError(404, "Unknown admin page"))).toBe("not-configured");
    expect(daemonAvailability(new ApiError(502, "daemon_unreachable"))).toBe("unreachable");
    expect(daemonAvailability(new ApiError(501, "endpoint_unsupported_by_daemon"))).toBe("unsupported");
  });
  it("classifies 429 and network failures as transient", () => {
    expect(daemonAvailability(new ApiError(429, "in flight"))).toBe("transient");
    expect(daemonAvailability(new ApiError(500, "x"))).toBe("transient");
    expect(daemonAvailability(new TypeError("Failed to fetch"))).toBe("transient");
  });
  it("a forwarded 503 without the proxy's code is not not-configured", () => {
    // Any upstream status other than 404 is forwarded as-is
    // (admin_daemon_handler.h:56); only the module's own 503 carries the code.
    expect(daemonAvailability(new ApiError(503, "Service Unavailable"))).toBe("transient");
  });
});

describe("toSnapshot", () => {
  const sample = (over: Partial<OverviewSample>): OverviewSample => ({
    at: 0,
    module: { ok: true, data: STATS },
    health: { ok: true, data: { status: "ok", version: "2.0.41" } },
    daemonStats: { ok: true, data: {} },
    ...over,
  });
  it("healthy sample", () => {
    const s = toSnapshot(sample({}));
    expect(s.daemon).toBe("ok");
    expect(s.module?.ipro_daemon_served).toBe(3122);
    expect(s.daemonStatsUnsupported).toBe(false);
    expect(s.belowFloor).toBe(false);
  });
  it("below the floor by version: health answers with an older version", () => {
    const s = toSnapshot(sample({ health: { ok: true, data: { status: "ok", version: "2.0.3" } } }));
    expect(s.daemon).toBe("ok");
    expect(s.belowFloor).toBe(true);
    expect(toSnapshot(sample({ health: { ok: true, data: { status: "ok", version: "dev" } } })).belowFloor).toBe(false);
  });
  it("a stats-only 429 carries the previous statistics forward", () => {
    const prev = toSnapshot(sample({ daemonStats: { ok: true, data: { errors: { total: 3 } } } }));
    const busy = { ok: false as const, error: new ApiError(429, "in flight") };
    const s = toSnapshot(sample({ daemonStats: busy }), prev);
    expect(s.daemon).toBe("ok");
    expect(s.daemonStats).toBe(prev.daemonStats);
    // Without a previous snapshot there is nothing to carry.
    expect(toSnapshot(sample({ daemonStats: busy })).daemonStats).toBeNull();
  });
  it("a transient health read keeps a running optimizer running", () => {
    const prev = toSnapshot(sample({}));
    const busy = { ok: false as const, error: new ApiError(429, "in flight") };
    const s = toSnapshot(sample({ health: busy, daemonStats: busy }), prev);
    expect(s.daemon).toBe("ok");
    expect(s.health).toBe(prev.health);
    expect(s.daemonStats).toBe(prev.daemonStats);
    // After an outage the previous view is not "ok": the sample stays transient.
    const down = toSnapshot(sample({
      health: { ok: false, error: new ApiError(502, "daemon_unreachable") },
      daemonStats: { ok: false, error: new ApiError(502, "daemon_unreachable") },
    }));
    expect(toSnapshot(sample({ health: busy }), down).daemon).toBe("transient");
  });
  it("below the floor: health answers, stats is not provided", () => {
    const s = toSnapshot(sample({ daemonStats: { ok: false, error: new ApiError(501, "endpoint_unsupported_by_daemon") } }));
    expect(s.daemon).toBe("ok");
    expect(s.daemonStats).toBeNull();
    expect(s.daemonStatsUnsupported).toBe(true);
  });
  it("absent optimizer: no daemon data, module unaffected", () => {
    const s = toSnapshot(sample({
      health: { ok: false, error: new ApiError(502, "daemon_unreachable") },
      daemonStats: { ok: false, error: new ApiError(502, "daemon_unreachable") },
    }));
    expect(s.daemon).toBe("unreachable");
    expect(s.health).toBeNull();
    expect(s.daemonStatsUnsupported).toBe(false);
    expect(s.module).not.toBeNull();
  });
  it("a non-object daemon body is treated as an empty object", () => {
    const s = toSnapshot(sample({
      health: { ok: true, data: "ok" as unknown as DaemonHealthResponse },
      daemonStats: { ok: true, data: null as unknown as DaemonStatsResponse },
    }));
    expect(s.health).toEqual({});
    expect(s.daemonStats).toEqual({});
  });
  it("failed module read: module is null", () => {
    expect(toSnapshot(sample({ module: { ok: false, error: new Error("x") } })).module).toBeNull();
  });
});

describe("variablesOf", () => {
  it("keeps finite numbers only", () => {
    expect(variablesOf({ variables: { a: 1, b: "2", c: Number.NaN } as unknown as Record<string, number>, maxlength: 0, timestamp: 0 })).toEqual({ a: 1 });
    expect(variablesOf(null)).toEqual({});
  });
});

describe("moduleSummary", () => {
  it("global statistics", () => {
    const m = moduleSummary(variablesOf(STATS));
    expect(m.active).toBe(true);
    expect(m.bytesSaved).toBe(12890192);
    expect(m.originalBytes).toBe(27678852);
    expect(m.savedPercent).toBe(47);
    expect(m.servedByOptimizer).toBe(3122);
    expect(m.inPlaceRequests).toBe(12006);
    expect(m.fetchFailures).toBe(0);
  });
  it("missing counters read as null, not zero", () => {
    const m = moduleSummary({ num_flushes: 12 });
    expect(m.active).toBe(true);
    expect(m.bytesSaved).toBeNull();
    expect(m.savedPercent).toBeNull();
    expect(m.servedByOptimizer).toBeNull();
    expect(m.inPlaceRequests).toBeNull();
    expect(m.fetchFailures).toBeNull();
  });
  it("empty statistics: not active, zeros are real zeros", () => {
    const zeros = Object.fromEntries(Object.keys(STATS.variables).map((k) => [k, 0]));
    const m = moduleSummary(zeros);
    expect(m.active).toBe(false);
    expect(m.bytesSaved).toBe(0);
    expect(m.savedPercent).toBeNull();
  });
  it("net savings are clamped at zero", () => {
    const m = moduleSummary({ css_filter_total_bytes_saved: -50, css_filter_total_original_bytes: 100 });
    expect(m.bytesSaved).toBe(0);
    expect(m.savedPercent).toBe(0);
  });
});

describe("daemonServeSavings", () => {
  it("sums every family; zero families add nothing", () => {
    const s = daemonServeSavings({
      serve_savings: {
        css: { hits: 197, optimized_bytes: 21447548, original_bytes: 21472396 },
        html: { hits: 0, optimized_bytes: 0, original_bytes: 0 },
        image: { hits: 45, optimized_bytes: 258379, original_bytes: 922228 },
        js: { hits: 0, optimized_bytes: 0, original_bytes: 0 },
      },
    });
    expect(s).toMatchObject({ saved: 688697, original: 22394624, percent: 3 });
  });
  it("null when nothing was served, the block is missing or malformed", () => {
    expect(daemonServeSavings({ serve_savings: { css: { original_bytes: 0, optimized_bytes: 0 } } })).toBeNull();
    expect(daemonServeSavings({})).toBeNull();
    expect(daemonServeSavings(null)).toBeNull();
    expect(daemonServeSavings({ serve_savings: { css: "x" } })).toBeNull();
  });
  it("a grown class reads negative, with the percent at zero", () => {
    expect(daemonServeSavings({ serve_savings: { css: { original_bytes: 10, optimized_bytes: 30 } } })).toMatchObject({ saved: -20, original: 10, percent: 0 });
  });
  it("saved stays within the original even if the daemon reports a negative optimized_bytes", () => {
    expect(daemonServeSavings({ serve_savings: { css: { original_bytes: 10, optimized_bytes: -1000 } } })).toMatchObject({
      saved: 10,
      original: 10,
      percent: 100,
    });
  });
});

describe("texts", () => {
  it("availabilityText names every state", () => {
    expect(availabilityText("not-configured").word).toBe("Not configured");
    expect(availabilityText("unreachable").word).toBe("Not answering");
    expect(availabilityText("unsupported").word).toBe("Outdated");
    expect(availabilityText("transient").word).toBe("Checking");
    expect(availabilityText("ok").word).toBe("Running");
  });
  it("optimizerStateText", () => {
    expect(optimizerStateText({ status: "ok", ready: true })).toEqual({ word: "Running", ok: true, busy: false });
    // ready:false means every worker thread is busy, not "starting".
    expect(optimizerStateText({ status: "ok", ready: false })).toEqual({ word: "Running", ok: true, busy: true });
    expect(optimizerStateText({ status: "degraded", ready: false })).toEqual({ word: "Status: degraded", ok: false, busy: true });
    expect(optimizerStateText({})).toEqual({ word: "Status: unknown", ok: false, busy: false });
    expect(optimizerStateText(null)).toEqual({ word: "Unknown", ok: false, busy: false });
  });
  it("optimizerStateText caps an unbroken status string", () => {
    const long = "x".repeat(200);
    const r = optimizerStateText({ status: long, ready: true });
    expect(r.word).toBe(`Status: ${"x".repeat(80)}…`);
  });
  it("optimizerFloor: at, above, below and unparsable versions", () => {
    expect(MIN_OPTIMIZER_VERSION).toBe("2.0.41");
    expect(optimizerFloor("2.0.41")).toBe("at-or-above");
    expect(optimizerFloor("v2.0.41-rc.1")).toBe("at-or-above");
    expect(optimizerFloor("2.0.42")).toBe("at-or-above");
    expect(optimizerFloor("2.1.0")).toBe("at-or-above");
    expect(optimizerFloor("2.0.3")).toBe("below");
    expect(optimizerFloor("1.99.99")).toBe("below");
    expect(optimizerFloor("dev")).toBe("unknown");
    expect(optimizerFloor("")).toBe("unknown");
    expect(optimizerFloor(undefined)).toBe("unknown");
    expect(optimizerFloor(2)).toBe("unknown");
    expect(optimizerFloor("2.0.41", "not-a-version")).toBe("unknown");
  });
  it("countText renders a dash for null", () => {
    expect(countText(null)).toBe("—");
    expect(countText(0)).toBe("0");
  });
  it("overviewScopeLine prefers the configuration's own scope over the admin path", () => {
    expect(overviewScopeLine(false, { scope: "global", host: "" })).toBe("Whole server (all hosts)");
    expect(overviewScopeLine(true, null)).toBe("Whole server (all hosts)");
    expect(overviewScopeLine(true, { scope: "vhost", host: "www.example.test:80", perHostStatistics: true })).toBe(
      "This host (www.example.test:80)",
    );
    expect(overviewScopeLine(false, null)).toBe("This host");
  });

  it("overviewScopeLine says a per-host console's figures are the whole server's exactly when per-host statistics are off", () => {
    expect(overviewScopeLine(false, { scope: "vhost", host: "www.example.test:80", perHostStatistics: false })).toBe(
      "This host (www.example.test:80). Per-host statistics are off, so these figures cover the whole server.",
    );
    expect(overviewScopeLine(true, { scope: "global", host: "", perHostStatistics: false })).toBe("Whole server (all hosts)");
  });

  it("overviewScopeLine names the host filter on the whole server, and only there", () => {
    expect(overviewScopeLine(true, null, "www.example.com")).toBe(
      "Filtered to www.example.com. Cards marked whole server are not filtered.",
    );
    expect(overviewScopeLine(false, { scope: "vhost", host: "" }, "www.example.com")).toBe("This host");
  });
});

describe("the message log in the sample", () => {
  const sample = (over: Partial<OverviewSample>): OverviewSample => ({
    at: 0,
    module: { ok: true, data: STATS },
    health: { ok: true, data: { status: "ok", version: "2.0.41" } },
    daemonStats: { ok: true, data: {} },
    ...over,
  });

  it("sampleOverview reads the grouped log over the last 15 minutes when the api can", async () => {
    const getMessageGroups = vi.fn(async (_w: number) => ({ groups: [] }));
    const s = await sampleOverview({ ...api(), getMessageGroups }, () => 42);
    expect(getMessageGroups).toHaveBeenCalledWith(900);
    expect(s.messages?.ok).toBe(true);
    expect((await sampleOverview(api())).messages).toBeUndefined();
  });

  it("sampleOverview leaves the log alone for a page that shows no findings", async () => {
    const getMessageGroups = vi.fn(async (_w: number) => ({ groups: [] }));
    const s = await sampleOverview({ ...api(), getMessageGroups }, () => 42, { messages: false });
    expect(getMessageGroups).not.toHaveBeenCalled();
    expect(s.messages).toBeUndefined();
    expect(s.module.ok && s.health.ok && s.daemonStats.ok).toBe(true);
    expect(toSnapshot(s).messages).toBeUndefined();
  });

  it("toSnapshot turns either answer into a digest; no read is no digest", () => {
    const grouped = toSnapshot(sample({ messages: { ok: true, data: { groups: [{ level: "warning", template: "t", count: 1, last_ms: 5 }] } } }));
    expect(grouped.messages?.source).toBe("module");
    expect(toSnapshot(sample({ messages: { ok: true, data: { messages: [] } } })).messages?.source).toBe("console");
    expect(toSnapshot(sample({})).messages).toBeUndefined();
  });

  it("a busy or unanswered log read carries the previous digest; any other failure is no data", () => {
    const prev = toSnapshot(sample({ messages: { ok: true, data: { groups: [] } } }));
    expect(toSnapshot(sample({ messages: { ok: false, error: new ApiError(429, "busy") } }), prev).messages).toBe(prev.messages);
    expect(toSnapshot(sample({ messages: { ok: false, error: new NetworkError() } }), prev).messages).toBe(prev.messages);
    expect(toSnapshot(sample({ messages: { ok: false, error: new ApiError(404, "Unknown admin page") } }), prev).messages).toBeNull();
    expect(toSnapshot(sample({ messages: { ok: false, error: new ApiError(429, "busy") } })).messages).toBeNull();
  });

  it("stamps the sample time and the build, and remembers the last outage", () => {
    const down = toSnapshot(
      sample({
        at: 100,
        health: { ok: false, error: new ApiError(502, "daemon_unreachable") },
        daemonStats: { ok: false, error: new ApiError(502, "daemon_unreachable") },
      }),
      null,
      "v1.16.0-dirty",
    );
    expect(down.at).toBe(100);
    expect(down.buildStamp).toBe("v1.16.0-dirty");
    expect(down.daemonDownAt).toBe(100);
    expect(toSnapshot(sample({ at: 200 }), down).daemonDownAt).toBe(100);
    expect(toSnapshot(sample({ at: 300 })).daemonDownAt).toBeNull();
  });
});

// The verdict sentence: one per case, every number with the scope and the
// time base of its own source, and never a number from a failed read.
describe("overviewVerdict", () => {
  const NOW = Date.UTC(2026, 0, 15, 12, 0, 0);
  const HOUR = 3_600_000;
  const MIN = 60_000;
  const MB = 1024 * 1024;
  // A module that counts no delivered sizes: the fallbacks.
  const active = moduleSummary({
    css_filter_total_bytes_saved: 1024 * 281,
    css_filter_total_original_bytes: 1024 * 1500,
    num_flushes: 40,
  });
  const idle = moduleSummary({ num_flushes: 0 });
  const clock = () => "10:25:51";
  // The delivered counters: this server's rewriting and the optimizer's cache, at zero.
  const SENT_ZERO = {
    image_served_original_bytes: 0,
    image_served_optimized_bytes: 0,
    css_served_original_bytes: 0,
    css_served_optimized_bytes: 0,
    javascript_served_original_bytes: 0,
    javascript_served_optimized_bytes: 0,
    ipro_daemon_served_image_original_bytes: 0,
    ipro_daemon_served_image_optimized_bytes: 0,
    ipro_daemon_served_css_original_bytes: 0,
    ipro_daemon_served_css_optimized_bytes: 0,
    ipro_daemon_served_js_original_bytes: 0,
    ipro_daemon_served_js_optimized_bytes: 0,
  };
  const delivered = (patch: Record<string, number>) => moduleSummary({ ...SENT_ZERO, num_flushes: 40, ...patch });
  // 21.5 MB of 22.4 MB saved by the module (96%), 4.3 MB by the optimizer's cache.
  const MODULE_SENT = { image_served_original_bytes: Math.round(22.4 * MB), image_served_optimized_bytes: Math.round(0.9 * MB) };
  const CACHE_SENT = { ipro_daemon_served_image_original_bytes: Math.round(6 * MB), ipro_daemon_served_image_optimized_bytes: Math.round(1.7 * MB) };
  const both = delivered({ ...MODULE_SENT, ...CACHE_SENT });

  function input(patch: Partial<VerdictInput> = {}): VerdictInput {
    return {
      wholeServer: true,
      at: NOW,
      down: false,
      lastAnswerAt: NOW,
      module: { summary: both, startMs: NOW - 5 * HOUR },
      optimizer: {
        availability: "ok",
        serves: { responses: 242, saved: 1024 * 673 },
        startMs: NOW - 3 * HOUR,
      },
      ...patch,
    };
  }
  const optimizer = (patch: Partial<VerdictInput["optimizer"]>): VerdictInput["optimizer"] => ({ ...input().optimizer, ...patch });
  const moduleOnly = optimizer({ availability: "not-configured", serves: null, startMs: null });
  const withModule = (summary: typeof active, startMs: number | null = NOW - 26 * HOUR) => ({ module: { summary, startMs } });
  /** The figure sentence: the verdict without its state word. */
  const figureSentence = (text: string, word: string) => text.slice(word.length + 2);

  it("what visitors received leads: the module's share and bytes, then the optimizer's cache, on one time base", () => {
    const v = overviewVerdict(input());
    expect(v.text).toBe(
      "Working. The module sent optimized responses 96% smaller (21.5 MB saved) and the optimizer's cache saved 4.30 MB, " +
        "since the web server started 5 h ago.",
    );
    expect(v).toMatchObject({ state: "working", word: "Working", lead: "delivered" });
    // One time base: the optimizer's own figure and its start are not in it.
    expect(v.text).not.toMatch(/673 KB|242|optimizer started/);
    // The figure sentence: at most 25 words, a percentage or bytes, and a time base.
    const sentence = figureSentence(v.text, v.word);
    expect(sentence.split(/\s+/).length).toBeLessThanOrEqual(25);
    expect(sentence).toMatch(/\d+%|\d+(\.\d+)? (B|KB|MB|GB)/);
    expect(sentence).toMatch(/since the web server started/);
  });

  it("never adds the two: the sentence states each, and the tile note keeps them apart", () => {
    const sum = both.delivered!.saved + both.cacheDelivered!.saved;
    const v = overviewVerdict(input());
    expect(v.text).not.toContain(formatBytes(sum));
    expect(v.text).toContain(formatBytes(both.delivered!.saved));
    expect(v.text).toContain(formatBytes(both.cacheDelivered!.saved));
    expect(notIncludedIn(TERMS.savedByModule)).toBe("Not included in Saved by the module.");
    // Each tile is one family's figure; neither is the sum.
    for (const f of [both.delivered!, both.cacheDelivered!]) {
      expect(deliveredTileText(f, false, "").context).not.toContain(formatBytes(sum));
    }
  });

  it("no optimizer: the module's figure alone", () => {
    const sent = delivered({ css_served_original_bytes: 830_761, css_served_optimized_bytes: 830_761 - 1024 * 503 });
    expect(overviewVerdict(input({ ...withModule(sent, NOW - 5 * HOUR), optimizer: moduleOnly })).text).toBe(
      "Working. The module sent optimized responses 62% smaller (503 KB saved) since the web server started 5 h ago.",
    );
  });

  it("names the host behind most of the module's figure in the sentence, in the split's window only", () => {
    const mostly = { host: "demo.example.test", share: "99%" };
    expect(overviewVerdict(input({ module: { summary: both, startMs: NOW - 5 * HOUR, mostly } })).text).toBe(
      "Working. The module sent optimized responses 96% smaller (21.5 MB saved, 99% of it for demo.example.test) and the optimizer's cache saved 4.30 MB, " +
        "since the web server started 5 h ago.",
    );
    const day = { module: figure(209_715_200, 52_428_800), cache: null };
    expect(overviewVerdict(input({ module: { summary: both, startMs: NOW - 10 * MIN, mostly, window: { kind: "day", day } } })).text).not.toContain("demo.example.test");
  });

  describe("right after a start: the window the sentence leads with", () => {
    // 5 B of 40.0 KB since the web server started 20 min ago; the log's last 24 hours hold 150 MB of 200 MB.
    const tiny = delivered({ css_served_original_bytes: 40_960, css_served_optimized_bytes: 40_955 });
    const day = { module: figure(209_715_200, 52_428_800), cache: figure(12_582_912, 11_534_336) };

    it("a young figure gives way to the log's last 24 hours, named as such, never the near-zero figure", () => {
      const v = overviewVerdict(input({ module: { summary: tiny, startMs: NOW - 20 * MIN, window: { kind: "day", day } }, optimizer: moduleOnly }));
      expect(v.text).toBe(
        // The optimizer's cache saved under 1% of the module's figure over the day: left to the tiles, as since a start.
        "Working. The module sent optimized responses 75% smaller (150 MB saved) over the last 24 hours, from the statistics log. " +
          "The web server started 20 min ago.",
      );
      expect(v.text).not.toMatch(/under 1%|\b3 B\b/);
    });

    it("also while warming up: the day leads, where the sentence said only when percentages show", () => {
      const v = overviewVerdict(input({ module: { summary: tiny, startMs: NOW - 10 * MIN, window: { kind: "day", day } }, optimizer: moduleOnly }));
      expect(v).toMatchObject({ state: "working", word: "Working" });
      expect(v.text).toContain("over the last 24 hours, from the statistics log. The web server started 10 min ago.");
    });

    it("without a log, a young figure near zero is too early, with no figure in the sentence", () => {
      const v = overviewVerdict(input({ module: { summary: tiny, startMs: NOW - 20 * MIN, window: { kind: "too-early" } }, optimizer: moduleOnly }));
      expect(v.text).toBe("Working. The web server started 20 min ago. Too early for figures since then.");
    });

    it("too early for the module's figure keeps the optimizer's cache's, where it is not minor", () => {
      const withCache = delivered({ css_served_original_bytes: 40_960, css_served_optimized_bytes: 40_955, ...CACHE_SENT });
      const v = overviewVerdict(input({ module: { summary: withCache, startMs: NOW - 20 * MIN, window: { kind: "too-early" } }, optimizer: moduleOnly }));
      expect(v.text).toBe("Working. The web server started 20 min ago. Too early for figures since then. The optimizer's cache saved 4.30 MB since then.");
      const later = overviewVerdict(input({ module: { summary: withCache, startMs: NOW - 5 * HOUR, window: { kind: "little-traffic" } }, optimizer: moduleOnly }));
      expect(later.text).toBe("Working. The web server started 5 h ago. Not enough traffic yet to show a saving. The optimizer's cache saved 4.30 MB since then.");
    });

    it("few bytes after many pages: little left to save, never a wait for traffic", () => {
      const v = overviewVerdict(input({ module: { summary: tiny, startMs: NOW - 5 * HOUR, window: { kind: "little-left" } }, optimizer: moduleOnly }));
      expect(v.text).toBe("Working. The web server started 5 h ago. Little left to save: the files the module sent were already almost as small as it can make them.");
    });

    it("little left is not said while something holds savings back", () => {
      const v = overviewVerdict(input({ module: { summary: tiny, startMs: NOW - 5 * HOUR, window: { kind: "held-back", by: "Domain not authorized (12)" } }, optimizer: moduleOnly }));
      expect(v.text).toBe("Working. The web server started 5 h ago. Little saved so far. Optional tuning may save more: Domain not authorized (12).");
    });

    it("after a configuration reload it says reloaded, in the sentence too", () => {
      const v = overviewVerdict(input({ module: { summary: tiny, startMs: NOW - 5 * HOUR, started: "reloaded", window: { kind: "little-traffic" } }, optimizer: moduleOnly }));
      expect(v.text).toBe("Working. The web server reloaded 5 h ago. Not enough traffic yet to show a saving.");
    });

    it("past 30 min over too few bytes it is not enough traffic yet; while the log is read, it says so", () => {
      const v = overviewVerdict(input({ module: { summary: tiny, startMs: NOW - 5 * HOUR, window: { kind: "little-traffic" } }, optimizer: moduleOnly }));
      expect(v.text).toBe("Working. The web server started 5 h ago. Not enough traffic yet to show a saving.");
      const r = overviewVerdict(input({ module: { summary: tiny, startMs: NOW - 5 * HOUR, window: { kind: "reading" } }, optimizer: moduleOnly }));
      expect(r.text).toBe("Working. The web server started 5 h ago. Reading the statistics log for the last 24 hours.");
      expect(r.text).not.toMatch(/under 1%|\b3 B\b/);
    });

    describe("the optimizer's cache's clause follows its tile's window", () => {
      // The module counted nothing since the start; the optimizer's cache 150 B saved of 200 KB.
      const cacheOnly = delivered({ ipro_daemon_served_image_original_bytes: 204_800, ipro_daemon_served_image_optimized_bytes: 204_650 });
      const cacheDay = { module: figure(0, 0), cache: figure(52_428_800, 31_457_280) };
      const verdictOf = (summary: typeof cacheOnly, startMs: number, cacheWindow: NonNullable<VerdictInput["module"]>["cacheWindow"]) =>
        overviewVerdict(input({ module: { summary, startMs, window: { kind: "since-start" }, cacheWindow }, optimizer: moduleOnly })).text;

      it("where it leads alone, a near-zero figure gives the state's words or its own day, as the tile does", () => {
        expect(verdictOf(cacheOnly, NOW - 20 * MIN, { kind: "too-early" })).toBe("Working. The web server started 20 min ago. Too early for figures since then.");
        expect(verdictOf(cacheOnly, NOW - 40 * MIN, { kind: "little-traffic" })).toBe(
          "Working. The web server started 40 min ago. Not enough traffic yet to show a saving.",
        );
        expect(verdictOf(cacheOnly, NOW - 40 * MIN, { kind: "day", day: cacheDay })).toBe(
          "Working. The optimizer's cache saved 20.0 MB over the last 24 hours, from the statistics log. The web server started 40 min ago.",
        );
        expect(verdictOf(cacheOnly, NOW - 40 * MIN, { kind: "reading" })).toBe(
          "Working. The web server started 40 min ago. Reading the statistics log for the last 24 hours.",
        );
        for (const w of [{ kind: "too-early" }, { kind: "little-traffic" }, { kind: "reading" }, { kind: "day", day: cacheDay }] as const) {
          expect(verdictOf(cacheOnly, NOW - 40 * MIN, w)).not.toContain("150 B");
        }
      });

      it("beside an unstated module figure, a cache figure that is not stated either gets no clause", () => {
        const both = delivered({
          css_served_original_bytes: 40_960,
          css_served_optimized_bytes: 40_955,
          // 20.0 KB saved of 200 KB: not minor beside the module's 5 B, but too few bytes for its tile.
          ipro_daemon_served_image_original_bytes: 204_800,
          ipro_daemon_served_image_optimized_bytes: 184_320,
        });
        const v = overviewVerdict(
          input({ module: { summary: both, startMs: NOW - 40 * MIN, window: { kind: "little-traffic" }, cacheWindow: { kind: "little-traffic" } }, optimizer: moduleOnly }),
        );
        expect(v.text).toBe("Working. The web server started 40 min ago. Not enough traffic yet to show a saving.");
      });

      it("while the module's day leads, a cache day its tile does not state is not in the sentence", () => {
        // The module's day 2.00 MB saved of 4.00 MB; the optimizer's cache's day 100 KB saved of 500 KB: not minor beside
        // it, but too few bytes for its tile.
        const moduleDay = { module: figure(4_194_304, 2_097_152), cache: figure(512_000, 409_600) };
        const tiny = delivered({ css_served_original_bytes: 40_960, css_served_optimized_bytes: 40_955 });
        const v = overviewVerdict(
          input({ module: { summary: tiny, startMs: NOW - 20 * MIN, window: { kind: "day", day: moduleDay }, cacheWindow: { kind: "too-early" } }, optimizer: moduleOnly }),
        );
        expect(v.text).toBe(
          "Working. The module sent optimized responses 50% smaller (2.00 MB saved) over the last 24 hours, from the statistics log. The web server started 20 min ago.",
        );
      });

      it("a stated module figure keeps its window; the cache's clause is in the cache's", () => {
        // The module 8.00 MB saved of 10.0 MB; the optimizer's cache 400 KB of 800 KB, both since a start 40 min ago.
        const both = delivered({
          image_served_original_bytes: 10_485_760,
          image_served_optimized_bytes: 2_097_152,
          ipro_daemon_served_image_original_bytes: 819_200,
          ipro_daemon_served_image_optimized_bytes: 409_600,
        });
        const of = (cacheWindow: NonNullable<VerdictInput["module"]>["cacheWindow"]) =>
          overviewVerdict(input({ module: { summary: both, startMs: NOW - 40 * MIN, window: { kind: "since-start" }, cacheWindow }, optimizer: moduleOnly })).text;
        expect(of({ kind: "day", day: cacheDay })).toBe(
          "Working. The module sent optimized responses 80% smaller (8.00 MB saved) since the web server started 40 min ago. " +
            "The optimizer's cache saved 20.0 MB over the last 24 hours, from the statistics log.",
        );
        expect(of({ kind: "little-traffic" })).toBe("Working. The module sent optimized responses 80% smaller (8.00 MB saved) since the web server started 40 min ago.");
        // In the same window, one sentence as before.
        expect(of({ kind: "since-start" })).toBe(
          "Working. The module sent optimized responses 80% smaller (8.00 MB saved) and the optimizer's cache saved 400 KB, since the web server started 40 min ago.",
        );
      });
    });
  });

  it("only the optimizer's cache sent anything: its figure alone, still on the web server's time base", () => {
    const v = overviewVerdict(input(withModule(delivered(CACHE_SENT), NOW - 5 * HOUR)));
    expect(v).toMatchObject({ lead: "delivered", text: "Working. The optimizer's cache saved 4.30 MB since the web server started 5 h ago." });
  });

  it("a per-host console states this host's two figures the same way", () => {
    expect(overviewVerdict(input({ wholeServer: false })).text).toBe(overviewVerdict(input()).text);
  });

  it("a per-host console whose module figures are minor leads with the optimizer's figure for the site, under the ledger's name", () => {
    // The module's own rewriting saved 50 B of 300 KB; the optimizer's cache 600 KB of 750 KB for the site.
    const minor = delivered({ css_served_original_bytes: 300 * 1024, css_served_optimized_bytes: 300 * 1024 - 50 });
    const site = { host: "www.example.test", saved: 600 * 1024, hits: 40, original: 750 * 1024 };
    const v = overviewVerdict(input({ wholeServer: false, ...withModule(minor, NOW - 8 * HOUR), optimizer: optimizer({ serves: null, site }) }));
    expect(v.lead).toBe("site");
    expect(v.text).toBe(
      "Working. The optimizer's own count: 600 KB saved on 40 responses for www.example.test (transfer bytes, compression included) since the optimizer started 3 h ago.",
    );
    // Compression is in that figure and not split out: no "% smaller" is made of it.
    expect(v.text).not.toMatch(/% smaller/);
    // The minor module figure is left to its tile, and the optimizer's cache's name is not borrowed.
    expect(v.text).not.toMatch(/under 1%|optimizer's cache/);
    expect(v.text).not.toMatch(/^Working\. The module sent optimized responses under 1%/);
  });

  it("the site's figure does not lead where the module's is not minor, on the whole server, or while the optimizer warms up", () => {
    const site = { host: "www.example.test", saved: 600 * 1024, hits: 40, original: 750 * 1024 };
    expect(overviewVerdict(input({ wholeServer: false, optimizer: optimizer({ site }) })).lead).toBe("delivered");
    const minor = delivered({ css_served_original_bytes: 300 * 1024, css_served_optimized_bytes: 300 * 1024 - 50 });
    expect(overviewVerdict(input({ ...withModule(minor, NOW - 8 * HOUR), optimizer: optimizer({ site }) })).lead).toBe("delivered");
    expect(
      overviewVerdict(input({ wholeServer: false, ...withModule(minor, NOW - 8 * HOUR), optimizer: optimizer({ site, startMs: NOW - 5 * MIN }) })).lead,
    ).toBe("delivered");
  });

  it("optimized responses that were larger are said so, not shown as a saving", () => {
    const larger = delivered({ css_served_original_bytes: 1000, css_served_optimized_bytes: 1512 });
    expect(overviewVerdict(input({ ...withModule(larger, NOW - 2 * HOUR), optimizer: moduleOnly })).text).toBe(
      "Working. The module sent optimized responses 512 B larger than their originals since the web server started 2 h ago.",
    );
  });

  it("a warm cache: nothing optimized anew, yet the sentence states what was saved in delivery", () => {
    const warm = delivered({ image_served_original_bytes: 4_000_000, image_served_optimized_bytes: 1_000_000, num_flushes: 0 });
    // No page flushed and no rewrite counted: the optimized responses sent are the traffic.
    expect(warm).toMatchObject({ active: true });
    expect(overviewVerdict(input({ ...withModule(warm, NOW - 2 * HOUR), optimizer: moduleOnly })).text).toBe(
      "Working. The module sent optimized responses 75% smaller (2.86 MB saved) since the web server started 2 h ago.",
    );
  });

  describe("where the module does not count delivered sizes", () => {
    it("whole server: the optimizer's own figure, on its own time base, named as the optimizer's", () => {
      const v = overviewVerdict(input(withModule(active)));
      expect(v.text).toBe(
        "Working. The optimizer counted 242 optimized responses served from its cache, 673 KB saved since the optimizer started 3 h ago.",
      );
      expect(v.lead).toBe("optimizer");
      // Counters that outlive the process: from their own start.
      const kept = overviewVerdict(input({ ...withModule(active), optimizer: optimizer({ event: "optimizer's counters", startMs: NOW - 8 * 24 * HOUR }) }));
      expect(kept.text).toBe(
        "Working. The optimizer counted 242 optimized responses served from its cache, 673 KB saved since the optimizer's counters started 8 d ago.",
      );
      expect(v.text).not.toContain("281 KB");
    });

    it("whole server, savings split: optimization leads and compression is named apart, never added in", () => {
      const serves = { responses: 400, saved: 10_000_000, optimization: 2_000_000, compression: 8_000_000 };
      const v = overviewVerdict(input({ ...withModule(active), optimizer: optimizer({ serves }) }));
      expect(v.text).toBe(
        "Working. The optimizer counted 400 optimized responses served from its cache since the optimizer started 3 h ago: 1.91 MB saved by optimization, and 7.63 MB by compression.",
      );
      expect(v.text).not.toContain("9.54 MB");
    });

    it("whole server: one response is singular, and served responses that grew state no saving", () => {
      expect(overviewVerdict(input({ ...withModule(active), optimizer: optimizer({ serves: { responses: 1, saved: 10 } }) })).text).toContain(
        "The optimizer counted 1 optimized response served from its cache, 10 B saved",
      );
      expect(overviewVerdict(input({ ...withModule(active), optimizer: optimizer({ serves: { responses: 5, saved: -40 } }) })).text).toBe(
        "Working. The optimizer counted 5 optimized responses served from its cache since the optimizer started 3 h ago.",
      );
    });

    it("then rewrite-time savings: per host, without an optimizer, or before it served", () => {
      const rewriting = "Working. 281 KB saved by rewriting since the web server started 1 d 2 h ago.";
      // The optimizer's whole-server figure is never stated as this site's.
      expect(overviewVerdict(input({ ...withModule(active), wholeServer: false }))).toMatchObject({ text: rewriting, lead: "module" });
      expect(overviewVerdict(input({ ...withModule(active), optimizer: moduleOnly }))).toMatchObject({ text: rewriting, lead: "module" });
      expect(overviewVerdict(input({ ...withModule(active), optimizer: optimizer({ serves: null }) }))).toMatchObject({
        text: rewriting,
        lead: "module",
      });
    });

    it("nothing sent yet counts as no delivered figure: the rewrite-time figure, never a delivered zero", () => {
      const fresh = delivered({ css_filter_total_bytes_saved: 2048, css_filter_total_original_bytes: 8192 });
      expect(fresh.delivered).toMatchObject({ counted: false, percent: null });
      expect(overviewVerdict(input({ ...withModule(fresh, NOW - 2 * HOUR), optimizer: moduleOnly })).text).toBe(
        "Working. 2.00 KB saved by rewriting since the web server started 2 h ago.",
      );
    });

    it("traffic without a saving, or without the savings counters, says so instead of a figure", () => {
      const nothing = moduleSummary({ css_filter_total_bytes_saved: 0, css_filter_total_original_bytes: 0, num_flushes: 3 });
      expect(overviewVerdict(input({ ...withModule(nothing, NOW - 2 * HOUR), optimizer: moduleOnly })).text).toBe(
        "Working. Nothing saved by rewriting since the web server started 2 h ago.",
      );
      const v = overviewVerdict(input({ ...withModule(moduleSummary({ num_flushes: 3 }), NOW - 2 * HOUR), optimizer: moduleOnly }));
      expect(v.text).toBe("Working. No rewrite savings are reported since the web server started 2 h ago.");
      expect(v.lead).toBeNull();
    });
  });

  it("too early: one wording, the start of the source the sentence would state, and no figure", () => {
    const v = overviewVerdict(input({ module: { summary: both, startMs: NOW - 3 * MIN } }));
    expect(v).toMatchObject({
      state: "warming",
      word: "Running",
      text: "Running. The web server started 3 min ago. Percentages show after 15 min.",
    });
    expect(v.text).not.toMatch(/KB|MB|%/);
    expect(overviewVerdict(input({ module: { summary: both, startMs: NOW - 30_000 } })).text).toBe(
      "Running. The web server started under 1 min ago. Percentages show after 15 min.",
    );
    // The optimizer's own figure (a module without delivered sizes) waits for
    // the optimizer's warm-up: until then the module's figure leads.
    expect(overviewVerdict(input({ ...withModule(active), optimizer: optimizer({ startMs: NOW - 4 * MIN }) }))).toMatchObject({
      state: "working",
      lead: "module",
      text: "Working. 281 KB saved by rewriting since the web server started 1 d 2 h ago.",
    });
  });

  it("right after a web server restart the optimizer's own figure still stands: not idle, and not early", () => {
    const v = overviewVerdict(input(withModule(idle, NOW - 20_000)));
    expect(v).toMatchObject({ state: "working", lead: "optimizer" });
    expect(v.text).toBe(
      "Working. The optimizer counted 242 optimized responses served from its cache, 673 KB saved since the optimizer started 3 h ago.",
    );
  });

  it("idle: running with no traffic; never a zero dressed up as a saving", () => {
    const v = overviewVerdict(input({ ...withModule(idle, NOW - 2 * HOUR), optimizer: moduleOnly }));
    expect(v).toMatchObject({ state: "idle", word: "Running", text: "Running. No traffic seen yet.", lead: null });
    // A fresh install is idle before it is early: the next steps matter more.
    expect(overviewVerdict(input({ ...withModule(idle, NOW - MIN), optimizer: moduleOnly })).state).toBe("idle");
    // An optimizer that served nothing does not change that.
    expect(overviewVerdict(input({ ...withModule(idle, NOW - 2 * HOUR), optimizer: optimizer({ serves: null }) })).state).toBe("idle");
    // On a per-host console the whole server's serves are not this site's traffic.
    expect(overviewVerdict(input({ ...withModule(idle, NOW - 2 * HOUR), wholeServer: false })).text).toBe("Running. No traffic seen yet.");
  });

  it("an optimizer that does not answer is said, without a figure of its own", () => {
    const down = optimizer({ availability: "unreachable", serves: null, startMs: null });
    expect(overviewVerdict(input({ ...withModule(active), optimizer: down })).text).toBe(
      "Working. 281 KB saved by rewriting since the web server started 1 d 2 h ago. The optimizer is not answering.",
    );
    expect(overviewVerdict(input({ ...withModule(idle), optimizer: down })).text).toBe(
      "Running. No traffic seen yet. The optimizer is not answering.",
    );
    // A busy refresh or an outdated optimizer adds nothing: the findings name those.
    for (const availability of ["transient", "unsupported"] as const) {
      expect(overviewVerdict(input({ ...withModule(active), optimizer: optimizer({ availability, serves: null }) })).text).toBe(
        "Working. 281 KB saved by rewriting since the web server started 1 d 2 h ago.",
      );
    }
  });

  it("disconnected: status unknown since the last answer, and no figure from before", () => {
    const v = overviewVerdict(input({ down: true, lastAnswerAt: NOW }), clock);
    expect(v).toMatchObject({
      state: "unknown",
      word: "Status unknown",
      text: "Status unknown. The web server has not answered since 10:25:51.",
      lead: null,
    });
    expect(overviewVerdict(input({ down: true, lastAnswerAt: null }), clock).text).toBe(
      "Status unknown. The web server has not answered.",
    );
  });

  it("a failed module read states no number, not even the optimizer's", () => {
    const v = overviewVerdict(input({ module: null }));
    expect(v).toMatchObject({ state: "unknown", text: "Status unknown.", lead: null });
    expect(v.text).not.toMatch(/\d/);
  });

  it("a failed module read over figures still on the page says why, and from when they are", () => {
    const at = new Date(2026, 0, 15, 10, 25, 51).getTime();
    const v = overviewVerdict(input({ module: null, staleFiguresAt: at }));
    expect(v).toMatchObject({
      state: "unknown",
      text: "Status unknown. The module statistics could not be read; the figures are from 10:25:51.",
      lead: null,
    });
    expect(v.text).not.toMatch(/KB|MB|242/);
    expect(overviewVerdict(input({ module: null, staleFiguresAt: null })).text).toBe("Status unknown.");
  });

  it("an unknown or unbelievable start is a start without an age, and never early", () => {
    expect(overviewVerdict(input({ ...withModule(active, null), optimizer: moduleOnly })).text).toBe(
      "Working. 281 KB saved by rewriting since the web server started.",
    );
    expect(overviewVerdict(input({ ...withModule(active), optimizer: optimizer({ startMs: NOW + HOUR }) })).text).toBe(
      "Working. The optimizer counted 242 optimized responses served from its cache, 673 KB saved since the optimizer started.",
    );
  });

  // The matrix: each state against the families a module can report.
  const families: [string, ModuleSummary, VerdictInput["optimizer"], LeadFigure | null][] = [
    ["both delivered families", both, input().optimizer, "delivered"],
    ["the module's delivered figure", delivered(MODULE_SENT), moduleOnly, "delivered"],
    ["the optimizer's cache only", delivered(CACHE_SENT), input().optimizer, "delivered"],
    ["the optimizer's own figure", active, input().optimizer, "optimizer"],
    ["rewrite-time savings", active, moduleOnly, "module"],
  ];
  it.each(families)("%s: working, early, unknown", (_name, summary, opt, lead) => {
    expect(overviewVerdict(input({ ...withModule(summary), optimizer: opt }))).toMatchObject({ state: "working", lead });
    // Early is the web server's start; the optimizer's own figure keeps its own time base.
    expect(overviewVerdict(input({ ...withModule(summary, NOW - MIN), optimizer: opt }))).toMatchObject(
      lead === "optimizer" ? { state: "working", lead } : { state: "warming", word: "Running", lead },
    );
    expect(overviewVerdict(input({ ...withModule(summary), optimizer: opt, down: true }))).toMatchObject({ state: "unknown", lead: null });
  });

  describe("deliveredTileText", () => {
    it("the share leads and the bytes follow; while early only the bytes so far", () => {
      expect(deliveredTileText(both.delivered!, false, "")).toEqual({ value: "96% smaller", context: "21.5 MB of 22.4 MB" });
      expect(deliveredTileText(both.delivered!, true, "")).toEqual({ value: "21.5 MB", context: "saved of 22.4 MB so far," });
      expect(deliveredTileText(delivered({}).delivered!, false, "no optimized response sent yet")).toEqual({
        value: "—",
        context: "no optimized response sent yet",
      });
      const larger = delivered({ css_served_original_bytes: 1000, css_served_optimized_bytes: 1512 }).delivered!;
      expect(deliveredTileText(larger, false, "")).toEqual({ value: "51% larger", context: "512 B more than 1,000 B" });
    });
    it("a stated share carries its base and window; a larger or empty figure states none", () => {
      expect(deliveredRatio(both.delivered!, "since the web server started 5 h ago")).toMatchObject({
        base: "bytes of the originals",
        window: "since the web server started 5 h ago",
        source: "module",
      });
      expect(deliveredRatio(delivered({}).delivered!, "x")).toBeNull();
      expect(deliveredRatio(delivered({ css_served_original_bytes: 1000, css_served_optimized_bytes: 1512 }).delivered!, "x")).toBeNull();
    });
  });

  it("the served share prints its base, by the request's original URL", () => {
    const rate = { percent: 75.18, served: 206, total: 274, excluded: null, mode: "optimizable" as const };
    expect(servedBaseText(rate)).toBe("206 of 274 requests by their original URL");
    expect(servedRatio(rate, "w")).toMatchObject({ part: 206, whole: 274, base: "CSS, JavaScript and image requests", window: "w" });
  });

  // The verdict x findings matrix: notes never weigh in (the page passes only
  // findings that need action); a plain warning keeps "Working" with its
  // colour; an error or a degraded warning says "Needs attention".
  describe("with findings", () => {
    const warning = { id: "admin-exposed", label: "Admin console reachable from the network", severity: "warning" as const };
    const degraded = { ...warning, id: "daemon-outdated", label: "Optimizer outdated", degraded: true };
    const error = { id: "write-failures", label: "Optimizer write failures", severity: "error" as const };
    const unreachable = { id: "daemon-unreachable", label: "Optimizer not answering", severity: "warning" as const, degraded: true };
    const states: [string, Partial<VerdictInput>][] = [
      ["working", {}],
      ["warming", { module: { summary: both, startMs: NOW - 2 * MIN } }],
      ["idle", { module: { summary: idle, startMs: NOW - 26 * HOUR }, optimizer: optimizer({ serves: null }) }],
    ];

    it.each(states)("%s: none keeps the words and colour of the sample", (state, patch) => {
      const plain = overviewVerdict(input(patch));
      const v = overviewVerdict(input({ ...patch, findings: [] }));
      expect(v).toEqual(plain);
      expect(v.state).toBe(state);
      expect(verdictLevel(v.state, v.attention ?? null)).toBe(state === "working" ? "ok" : "info");
    });

    it.each(states)("%s: a plain warning keeps the word, in the warning colour", (state, patch) => {
      const plain = overviewVerdict(input(patch));
      const v = overviewVerdict(input({ ...patch, findings: [warning] }));
      expect(v.state).toBe(state);
      expect(v.text).toBe(plain.text);
      expect(v.attention).toBe("warning");
      expect(verdictLevel(v.state, v.attention ?? null)).toBe("warning");
    });

    it.each(states)("%s: a degraded warning says Needs attention, with the finding's title", (_state, patch) => {
      const plain = overviewVerdict(input(patch));
      const v = overviewVerdict(input({ ...patch, findings: [warning, degraded] }));
      expect(v).toMatchObject({ state: "attention", word: "Needs attention", attention: "warning" });
      // The figure sentence follows; "Working. " goes, "Running, no traffic ..." stays whole.
      const rest = plain.text.startsWith(`${plain.word}. `) ? plain.text.slice(plain.word.length + 2) : plain.text;
      expect(v.text).toBe(`Needs attention. Optimizer outdated. ${rest}`);
      expect(verdictLevel(v.state, v.attention ?? null)).toBe("warning");
    });

    it.each(states)("%s: an error says Needs attention, in red", (_state, patch) => {
      const v = overviewVerdict(input({ ...patch, findings: [warning, error] }));
      expect(v).toMatchObject({ state: "attention", word: "Needs attention", attention: "error" });
      expect(v.text.startsWith("Needs attention. Optimizer write failures. ")).toBe(true);
      expect(verdictLevel(v.state, v.attention ?? null)).toBe("error");
    });

    it("an optimizer that does not answer: the module keeps rewriting, with its own figure", () => {
      const delivered = moduleSummary({
        css_filter_total_bytes_saved: 1024 * 503,
        css_filter_total_original_bytes: 1024 * 1500,
        num_flushes: 40,
      });
      const v = overviewVerdict(
        input({
          module: { summary: delivered, startMs: NOW - 5 * HOUR },
          optimizer: optimizer({ availability: "unreachable", serves: null }),
          findings: [unreachable],
        }),
      );
      expect(v.text).toBe(
        "Needs attention. The optimizer is not answering. The module keeps rewriting on its own: 503 KB saved since the web server started 5 h ago.",
      );
      expect(verdictLevel(v.state, v.attention ?? null)).toBe("warning");
    });

    it("an unknown state stays unknown and colourless, whatever the findings", () => {
      const v = overviewVerdict(input({ down: true, findings: [error] }));
      expect(v.state).toBe("unknown");
      expect(verdictLevel(v.state, v.attention ?? null)).toBe("neutral");
    });
  });
});

describe("optimizerServes", () => {
  it("adds up the served classes; nothing served or no block is null", () => {
    const stats = {
      serve_savings: {
        css: { hits: 12, original_bytes: 4000, optimized_bytes: 1000 },
        image: { hits: 30, original_bytes: 9000, optimized_bytes: 6000 },
        html: { hits: 0, original_bytes: 0, optimized_bytes: 0 },
      },
    } as unknown as DaemonStatsResponse;
    expect(optimizerServes(stats)).toEqual({ responses: 42, saved: 6000 });
    expect(optimizerServes(null)).toBeNull();
    expect(optimizerServes({ serve_savings: { css: { hits: 0, original_bytes: 0, optimized_bytes: 0 } } } as unknown as DaemonStatsResponse)).toBeNull();
  });
});

describe("serveShareJudgement", () => {
  const rate = (percent: number | null, mode: "optimizable" | "all-in-place") => ({ percent, served: 7, total: 1651, excluded: null, mode });
  it("a low share over all requests is ordinary; over cacheable requests it points at Savings", () => {
    expect(serveShareJudgement(rate(0, "all-in-place"), false)).toMatch(/^Normal when most requests are pages/);
    expect(serveShareJudgement(rate(3, "optimizable"), false)).toBe("Low for CSS, JavaScript and images. Savings shows why.");
  });
  it("says nothing while warming up, for an ordinary share, or without a share", () => {
    expect(serveShareJudgement(rate(0, "all-in-place"), true)).toBeNull();
    expect(serveShareJudgement(rate(10, "all-in-place"), false)).toBeNull();
    expect(serveShareJudgement(rate(null, "all-in-place"), false)).toBeNull();
    expect(serveShareJudgement(null, false)).toBeNull();
  });
});

// One wording for a time base, used by the sentence and by the tiles.
describe("timeBase", () => {
  const NOW = Date.UTC(2026, 0, 15, 12, 0, 0);
  it("names the source and the age of its start", () => {
    expect(timeBase("module", NOW - 3 * 3_600_000, NOW)).toMatchObject({
      text: "since the web server started 3 h ago",
      ago: "3 h ago",
      warming: false,
      iso: new Date(NOW - 3 * 3_600_000).toISOString(),
    });
    expect(timeBase("optimizer", NOW - 26 * 3_600_000, NOW).text).toBe("since the optimizer started 1 d 2 h ago");
    expect(timeBase("optimizer", NOW - 30_000, NOW)).toMatchObject({
      text: "since the optimizer started under 1 min ago",
      warming: true,
    });
    expect(timeBase("module", NOW - 14 * 60_000, NOW)).toMatchObject({ text: "since the web server started 14 min ago", warming: true });
    expect(timeBase("module", NOW - 15 * 60_000, NOW).warming).toBe(false);
    expect(timeBase("module", NOW - 3 * 3_600_000, NOW, "reloaded").text).toBe("since the web server reloaded 3 h ago");
  });
  it("an unknown or unbelievable start has no age, no tooltip and is never warming", () => {
    for (const start of [null, 0, -5, NOW + 3_600_000]) {
      expect(timeBase("module", start, NOW), String(start)).toEqual({
        text: "since the web server started",
        ago: null,
        iso: null,
        warming: false,
      });
    }
    expect(timeBase("optimizer", null, NOW).text).toBe("since the optimizer started");
  });
  it("the sentence uses the same words", () => {
    const summary = moduleSummary({ css_filter_total_bytes_saved: 2048, css_filter_total_original_bytes: 4096, num_flushes: 1 });
    const v = overviewVerdict({
      wholeServer: false,
      at: NOW,
      down: false,
      lastAnswerAt: NOW,
      module: { summary, startMs: NOW - 3 * 3_600_000 },
      optimizer: { availability: "not-configured", serves: null, startMs: null },
    });
    expect(v.text).toContain(timeBase("module", NOW - 3 * 3_600_000, NOW).text);
  });
});

describe("verdictLevel and findingsMark", () => {
  it("the strip's colour repeats the verdict's word when nothing needs action", () => {
    expect(verdictLevel("working")).toBe("ok");
    expect(verdictLevel("warming")).toBe("info");
    expect(verdictLevel("idle")).toBe("info");
    expect(verdictLevel("unknown")).toBe("neutral");
  });
  it("findings that need action are marked in a word, by their worst level", () => {
    expect(findingsMark("error", true)).toEqual({ level: "error", word: "Error" });
    expect(findingsMark("warning", true)).toEqual({ level: "warning", word: "Warning" });
    expect(findingsMark("info", false)).toBeNull();
    expect(findingsMark("healthy", false)).toBeNull();
    // "Module statistics unavailable" is a warning level without a finding: no mark.
    expect(findingsMark("warning", false)).toBeNull();
  });
});

describe("unusableResourcesText", () => {
  const all = { fetchFailures: 24, rememberedUncacheable: 24, failedFetches: 5, resourceFetches: 1204 };
  it("says the two separate counters in two sentences, never a sum", () => {
    expect(unusableResourcesText(all)).toEqual({
      scale: "of 1,204 resource fetches",
      remembered: "Not fetched again, remembered as not cacheable: 24 times.",
      network: "Fetches that failed or returned an error, by the fetcher: 5.",
      notFound: null,
    });
    for (const line of Object.values(unusableResourcesText(all))) {
      expect(line ?? "").not.toMatch(/includ|total|29/);
    }
  });
  it("either sentence can be absent on its own", () => {
    expect(unusableResourcesText({ ...all, failedFetches: null })).toMatchObject({ network: null, remembered: "Not fetched again, remembered as not cacheable: 24 times." });
    expect(unusableResourcesText({ ...all, rememberedUncacheable: null })).toMatchObject({
      remembered: null,
      network: "Fetches that failed or returned an error, by the fetcher: 5.",
    });
    expect(unusableResourcesText({ ...all, rememberedUncacheable: 1 }).remembered).toBe("Not fetched again, remembered as not cacheable: 1 time.");
    // Its own counter: said beside a 0 tile too, and absent at 0.
    expect(unusableResourcesText({ ...all, fetchFailures: 0 }).remembered).toBe("Not fetched again, remembered as not cacheable: 24 times.");
    expect(unusableResourcesText({ ...all, rememberedUncacheable: 0 })).toMatchObject({ remembered: null });
    // The network counter is its own.
    expect(unusableResourcesText({ ...all, fetchFailures: 0, rememberedUncacheable: 0 }).network).toBe(
      "Fetches that failed or returned an error, by the fetcher: 5.",
    );
    // A healthy tile carries no line about failures; a 0 beside unusable resources still says they were not network failures.
    expect(unusableResourcesText({ ...all, fetchFailures: 0, rememberedUncacheable: 0, failedFetches: 0 }).network).toBeNull();
    // Beside unusable resources, no failed fetch is said in words, never as a bare 0 under "4 of 20 resource fetches",
    // and only as what the fetcher counted: with no fetch counted (a native fetcher feeds no such counter) nothing is said.
    expect(unusableResourcesText({ ...all, failedFetches: 0, fetcherFetches: 12 }).network).toBe(
      "The fetcher counted no fetch that failed or returned an error among its 12 fetches.",
    );
    expect(unusableResourcesText({ ...all, failedFetches: 0, fetcherFetches: 0 }).network).toBeNull();
    expect(unusableResourcesText({ ...all, failedFetches: 0, fetcherFetches: null }).network).toBeNull();
    expect(unusableResourcesText({ ...all, failedFetches: 0 }).network).toBeNull();
  });
  it("the failed fetches on the fetcher's own base, and the not-found answers for optimized URLs", () => {
    // The live case: the tile reads 0, while 8 of 10 fetches failed or returned an error and 8 visitors got a 404.
    const live = { fetchFailures: 0, rememberedUncacheable: 0, failedFetches: 8, resourceFetches: 10, fetcherFetches: 10, optimizedNotFound: 8 };
    expect(unusableResourcesText(live)).toEqual({
      scale: null,
      remembered: null,
      network: "Fetches that failed or returned an error, by the fetcher: 8 of its 10 fetches.",
      notFound: 'Requests for optimized URLs answered "not found": 8.',
    });
    expect(unusableResourcesText({ ...live, fetcherFetches: null }).network).toBe("Fetches that failed or returned an error, by the fetcher: 8.");
    expect(unusableResourcesText({ ...live, optimizedNotFound: 0 }).notFound).toBeNull();
    expect(unusableResourcesText({ ...live, optimizedNotFound: null }).notFound).toBeNull();
  });
  it("the scale only where the fetch count is reported", () => {
    expect(unusableResourcesText({ ...all, resourceFetches: null }).scale).toBeNull();
    expect(unusableResourcesText({ ...all, fetchFailures: null }).scale).toBeNull();
    expect(unusableResourcesText({ ...all, fetchFailures: 0 }).scale).toBeNull();
  });
});

describe("responseHeaderCheck", () => {
  const grep = "grep -i -E 'x-mod-pagespeed|x-page-speed'";
  it("checks the site's root on the console's own origin", () => {
    expect(responseHeaderCheck("https://www.example.test")).toBe(`curl -sI 'https://www.example.test/' | ${grep}`);
  });
  it("keeps a non-default port", () => {
    expect(responseHeaderCheck("http://site-a.test:8080")).toBe(`curl -sI 'http://site-a.test:8080/' | ${grep}`);
  });
  it("turns curl's URL patterns off for an IPv6 literal", () => {
    expect(responseHeaderCheck("http://[::1]:8080")).toBe(`curl -gsI 'http://[::1]:8080/' | ${grep}`);
  });
  it("leaves a prefixed mount out: the origin carries no path", () => {
    // A console at /prefix/pagespeed_admin still has the bare origin.
    expect(responseHeaderCheck(new URL("https://site-a.test/prefix/pagespeed_admin/").origin)).toBe(
      `curl -sI 'https://site-a.test/' | ${grep}`,
    );
  });
  it("falls back to a generic host for an origin that is not http(s)", () => {
    expect(responseHeaderCheck("null")).toBe(`curl -sI 'http://example.com/' | ${grep}`);
    expect(responseHeaderCheck("http://a.test/x'y")).toBe(`curl -sI 'http://example.com/' | ${grep}`);
  });
});

describe("setupChecklist", () => {
  const base = {
    rewriting: "on",
    traffic: false,
    adminExposed: false,
    adminPublic: false,
    logUnreadable: false,
    optimizer: "not-configured" as const,
  };
  const states = (input: Parameters<typeof setupChecklist>[0]) =>
    Object.fromEntries(setupChecklist(input).map((c) => [c.id, c.state]));

  it("lists the five checks in order", () => {
    expect(setupChecklist(base).map((c) => c.label)).toEqual([
      "Module loaded",
      "Rewriting on",
      "Traffic seen",
      "Admin access restricted",
      "Optimizer: not configured (optional)",
    ]);
    expect(states(base)).toEqual({ module: "done", rewriting: "done", traffic: "todo", admin: "unknown", optimizer: "optional" });
  });
  it("reads rewriting from the configuration's state line", () => {
    expect(states({ ...base, rewriting: "off" }).rewriting).toBe("warn");
    expect(setupChecklist({ ...base, rewriting: "standby" })[1].detail).toBe("The configuration sets rewriting standby.");
    expect(states({ ...base, rewriting: null }).rewriting).toBe("unknown");
  });
  it("reads admin access from the admin rule, never ticks it from a log line that is not there", () => {
    expect(states({ ...base, adminExposed: true }).admin).toBe("warn");
    const pub = setupChecklist({ ...base, adminPublic: true })[3];
    expect([pub.label, pub.state]).toEqual(["Admin access: public by configuration", "warn"]);
    expect(states({ ...base, logUnreadable: true }).admin).toBe("unknown");
    const quiet = setupChecklist(base)[3];
    expect([quiet.state, quiet.detail]).toEqual(["unknown", "No admin request from another address in the log so far."]);
    for (const over of [{}, { adminPublic: true }, { logUnreadable: true }, { adminExposed: true }])
      expect(states({ ...base, ...over }).admin).not.toBe("done");
  });
  it("names the optimizer's state", () => {
    expect(states({ ...base, optimizer: "ok" }).optimizer).toBe("done");
    expect(states({ ...base, optimizer: "unreachable" }).optimizer).toBe("warn");
    expect(states({ ...base, optimizer: "transient" }).optimizer).toBe("unknown");
    expect(states({ ...base, traffic: true }).traffic).toBe("done");
  });
});

describe("soFarText", () => {
  it("marks a figure as so far, and leaves a dash alone", () => {
    expect(soFarText("96%")).toBe("96% so far");
    expect(soFarText("—")).toBe("—");
  });
});

describe("minorCacheFigure", () => {
  const fig = (original: number, sent: number) => ({
    original,
    sent,
    saved: original - sent,
    percent: original > 0 ? (Math.abs(original - sent) / original) * 100 : null,
    percentOver: false,
    direction: sent < original ? ("smaller" as const) : sent > original ? ("larger" as const) : ("same" as const),
    counted: original > 0 || sent > 0,
  });
  it("is minor under 1% of the module's saving, or under 1% smaller itself", () => {
    // The live case: 4.66 KB saved of 974 KB beside the module's 35.6 MB.
    const module = fig(37_500_000, 1_900_000);
    expect(minorCacheFigure(fig(974_000, 969_340), module)).toBe(true);
    expect(minorCacheFigure(fig(1_000_000, 500_000), module)).toBe(false);
    expect(minorCacheFigure(fig(100_000, 99_500), fig(100_000, 99_000))).toBe(true);
    // Without a module figure there is nothing to be minor beside; larger is never minor.
    expect(minorCacheFigure(fig(974_000, 969_340), null)).toBe(false);
    expect(minorCacheFigure(fig(974_000, 980_000), module)).toBe(false);
  });
});

describe("htmlCacheLine", () => {
  const since = "since the web server started 6 h ago";
  // 26,600 of 45,110 lookups served (the served figure everywhere); 69,206 answered by class, 300 of them as
  // Markdown, which the base leaves out. The stored-page answers (27,005, HEAD included) are not the figure.
  const vars = {
    daemon_html_served_html: 27_005,
    daemon_html_served_html_markdown_preference: 300,
    daemon_markdown_served: 300,
    daemon_html_agent_class_c1: 1_206,
    daemon_html_agent_class_c3: 8_000,
    daemon_html_agent_class_c4: 60_000,
    daemon_html_lookup_served_agent: 6_600,
    daemon_html_lookup_served_browser: 20_000,
    daemon_html_lookup_miss_agent: 3_510,
    daemon_html_lookup_miss_browser: 15_000,
  };
  const serving = { vars, mode: "serve-cached-html" as const, wholeServer: false, since, optimizer: "in-use" as const };

  it("says the share served, its counts and time base, and the hit rate", () => {
    expect(htmlCacheLine(serving)).toEqual({
      name: "HTML cache (experimental)",
      text:
        "39% of HTML pages answered were served from the cache (26,600 of 68,906 since the web server started 6 h ago); " +
        "HTML cache hit rate 59% of 45,110 pages looked up.",
      tile: {
        value: "39%",
        context: "of HTML pages served from the cache",
        base: "26,600 of 68,906 pages answered since the web server started 6 h ago",
      },
    });
  });

  it("gives the same share as the Cache Summary's row on the same figures", () => {
    const row = htmlRow({ vars, optimizer: "in-use", mode: "serve-cached-html", wholeServer: false, breakerLeaf: true });
    expect(row.kind).toBe("rate");
    const percent = row.kind === "rate" ? row.percent : "";
    expect(htmlCacheLine(serving)?.text.startsWith(`${percent} of HTML pages answered`)).toBe(true);
  });

  it("is shown only where the HTML cache is set to serve", () => {
    expect(htmlCacheLine({ ...serving, mode: "serve-variants" })).not.toBeNull();
    expect(htmlCacheLine({ ...serving, mode: "report-only" })).toBeNull();
    expect(htmlCacheLine({ ...serving, mode: "off" })).toBeNull();
    expect(htmlCacheLine({ ...serving, mode: null })).toBeNull();
    // The whole-server console counts every host: a host that served from the cache is enough.
    expect(htmlCacheLine({ ...serving, mode: "off", wholeServer: true })).not.toBeNull();
    const none = { ...vars, daemon_html_served_html: 0, daemon_html_lookup_served_agent: 0, daemon_html_lookup_served_browser: 0 };
    expect(htmlCacheLine({ ...serving, mode: "off", wholeServer: true, vars: none })).toBeNull();
  });

  it("waits for 20 HTML pages answered", () => {
    const few = { daemon_html_served_html: 5, daemon_html_agent_class_c4: 19 };
    expect(htmlCacheLine({ ...serving, vars: few })).toBeNull();
    expect(htmlCacheLine({ ...serving, vars: { ...few, daemon_html_agent_class_c4: 20 } })?.text).toBe(
      "25% of HTML pages answered were served from the cache (5 of 20 since the web server started 6 h ago).",
    );
  });

  it("with class counting off, gives the pages served, from 20 on, without a hit rate", () => {
    const noBase = { daemon_html_served_html: 26_705 };
    expect(htmlCacheLine({ ...serving, vars: noBase })?.text).toBe(
      "26,705 pages served from the cache since the web server started 6 h ago.",
    );
    expect(htmlCacheLine({ ...serving, vars: { daemon_html_served_html: 19 } })).toBeNull();
  });

  it("gives the pages served alone when more were served than the base counts (served HEAD requests)", () => {
    const over = { daemon_html_served_html: 50, daemon_html_agent_class_c4: 40 };
    expect(htmlCacheLine({ ...serving, vars: over })?.text).toBe("50 pages served from the cache since the web server started 6 h ago.");
    expect(htmlCacheLine({ ...serving, vars: over })?.text).not.toContain("50 of 40");
    // The same form as the Cache Summary's row on these figures.
    const row = htmlRow({ vars: over, optimizer: "in-use", mode: "serve-cached-html", wholeServer: false, breakerLeaf: true });
    expect(row).toEqual({ kind: "count", text: "50 pages served from the cache" });
    // Below 20 pages served it still waits.
    expect(htmlCacheLine({ ...serving, vars: { daemon_html_served_html: 15, daemon_html_agent_class_c4: 10 } })).toBeNull();
  });

  it("is hidden wherever the Cache Summary's row says a state in place of a figure", () => {
    const tripped = {
      state: "content",
      counter: "",
      counterText: "",
      since: null,
      sinceMs: 1_700_000_000_000,
    } as unknown as HtmlCacheBreakerView;
    const cases = [
      { ...serving, breaker: tripped },
      { ...serving, optimizer: "not-usable" as const },
      { ...serving, optimizer: "none" as const },
      {
        ...serving,
        vars: {
          ...vars,
          daemon_html_served_html: 0,
          daemon_html_served_html_markdown_preference: 0,
          daemon_html_lookup_served_agent: 0,
          daemon_html_lookup_served_browser: 0,
        },
      },
    ];
    for (const input of cases) {
      const row = htmlRow({
        vars: input.vars,
        optimizer: input.optimizer,
        mode: input.mode,
        wholeServer: input.wholeServer,
        breakerLeaf: true,
        breakerTrippedAtMs: "breaker" in input ? input.breaker.sinceMs : undefined,
      });
      expect(row.kind === "text" || row.kind === "absent").toBe(true);
      expect(htmlCacheLine(input)).toBeNull();
    }
    // An armed breaker, or one not read, leaves the line.
    expect(htmlCacheLine({ ...serving, breaker: "armed" })).not.toBeNull();
    expect(htmlCacheLine({ ...serving, breaker: null })).not.toBeNull();
    // Until the optimizer's state is known, nothing is said.
    expect(htmlCacheLine({ ...serving, optimizer: null })).toBeNull();
  });

  it("names the optimizer's availability as the Cache Summary does", () => {
    expect(optimizerStateOf(null)).toBeNull();
    expect(optimizerStateOf("ok")).toBe("in-use");
    expect(optimizerStateOf("not-configured")).toBe("none");
    expect(optimizerStateOf("unreachable")).toBe("not-usable");
    expect(optimizerStateOf("unsupported")).toBe("not-usable");
    expect(optimizerStateOf("transient")).toBe("not-usable");
  });
});

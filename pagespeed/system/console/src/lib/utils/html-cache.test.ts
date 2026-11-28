// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.

import { describe, expect, it } from "vitest";
import { STAT_DESCRIPTIONS, statDescriptionSource } from "../data/stat-descriptions";
import {
  HTML_CACHE_WARNINGS,
  HTML_CACHE_TEXT,
  CONFIG_RETRY_FIRST_MS,
  CONFIG_RETRY_MAX_MS,
  configRetryDelayMs,
  HTML_CACHE_BREAKER_TEXT,
  breakerTime,
  breakerWanted,
  htmlCacheBreakerView,
  htmlCacheMode,
  htmlCacheView,
  rearmMessage,
} from "./html-cache";

describe("configRetryDelayMs", () => {
  it("doubles the wait for each failure in a row, up to the cap", () => {
    expect(configRetryDelayMs(1)).toBe(CONFIG_RETRY_FIRST_MS);
    expect(configRetryDelayMs(2)).toBe(2 * CONFIG_RETRY_FIRST_MS);
    expect(configRetryDelayMs(3)).toBe(4 * CONFIG_RETRY_FIRST_MS);
    expect(configRetryDelayMs(10)).toBe(CONFIG_RETRY_MAX_MS);
    expect(configRetryDelayMs(10_000)).toBe(CONFIG_RETRY_MAX_MS);
  });
});

describe("htmlCacheView", () => {
  it("is off when no counter moved", () => {
    const view = htmlCacheView({});
    expect(view.state).toBe("off");
    expect(view.wouldStorePercent).toBeNull();
    expect(view.reasons).toEqual([]);
  });

  it("says unavailable when only the unavailable counter moved", () => {
    expect(htmlCacheView({ daemon_html_unavailable: 3 }).state).toBe("unavailable");
  });

  it("computes the share and orders the reasons", () => {
    const view = htmlCacheView({
      daemon_html_evaluated: 8,
      daemon_html_would_store: 2,
      daemon_html_refused: 6,
      daemon_html_refused_vary: 1,
      daemon_html_refused_no_lifetime: 4,
      daemon_html_refused_cookie_request: 1,
      daemon_html_refused_url: 0,
    });
    expect(view.state).toBe("reporting");
    expect(view.wouldStorePercent).toBe(25);
    expect(view.reasons).toEqual([
      { name: "no_lifetime", count: 4 },
      { name: "cookie_request", count: 1 },
      { name: "vary", count: 1 },
    ]);
  });

  it("takes the state from the configured mode when it is known", () => {
    expect(htmlCacheView({}, "report-only").state).toBe("waiting");
    expect(htmlCacheView({ daemon_html_evaluated: 4 }, "off").state).toBe("off");
    expect(htmlCacheView({ daemon_html_unavailable: 2 }, "report-only").state).toBe("unavailable");
    const view = htmlCacheView({ daemon_html_evaluated: 4, daemon_html_unavailable: 2 }, "report-only");
    expect(view.state).toBe("reporting");
    expect(view.unavailable).toBe(2);
  });

  it("reads the mode from the configuration text", () => {
    const listed = "Version: 14: on\n\nOptions\n  DaemonHtmlCache (dhc)   report-only\n  LogDir (ld)  /tmp\n";
    expect(htmlCacheMode({ config: "", effective_config: listed })).toBe("report-only");
    expect(htmlCacheMode({ config: listed })).toBe("report-only");
    expect(htmlCacheMode({ config: "Version: 14: on\n\nOptions\n  DaemonHtmlCache (dhc)  off\n" })).toBe("off");
    // Not listed: the option is at its default.
    expect(htmlCacheMode({ config: "Version: 14: on\n\nOptions\n" })).toBe("off");
    expect(htmlCacheMode(null)).toBeNull();
    expect(htmlCacheMode({ status: "busy" })).toBeNull();
  });

  it("treats malformed counters as zero", () => {
    const view = htmlCacheView({ daemon_html_evaluated: "x", daemon_html_refused_vary: -2 });
    expect(view.state).toBe("off");
    expect(view.reasons).toEqual([]);
  });
});

describe("serve-variants", () => {
  it("reads serve-variants from the configuration text", () => {
    const listed = "Version: 14: on\n\nOptions\n  DaemonHtmlCache (dhc)   serve-variants\n";
    expect(htmlCacheMode({ config: listed })).toBe("serve-variants");
    expect(htmlCacheView({}, "serve-variants").state).toBe("waiting");
    expect(htmlCacheView({}, "serve-variants").mode).toBe("serve-variants");
  });

  it("splits the Markdown 200s by coding and counts the compressed copies not sent", () => {
    const view = htmlCacheView(
      {
        daemon_markdown_served: 6,
        daemon_markdown_served_br: 3,
        daemon_markdown_served_gzip: 2,
        daemon_markdown_served_identity: 1,
        daemon_markdown_encoded_copy_missing: 4,
        daemon_markdown_encoded_copy_unbound: 1,
        daemon_markdown_compress_demand_sent: 2,
        daemon_markdown_coded_fallback: 3,
        daemon_markdown_fallthrough_no_acceptable_encoding: 5,
      },
      "serve-variants",
    );
    expect(view.markdownServedBr).toBe(3);
    expect(view.markdownServedGzip).toBe(2);
    expect(view.markdownServedIdentity).toBe(1);
    expect(view.encodedCopyMissing).toBe(4);
    expect(view.encodedCopyUnbound).toBe(1);
    expect(view.compressDemandSent).toBe(2);
    expect(view.codedFallback).toBe(3);
    expect(view.fallthroughs).toEqual([{ name: "no_acceptable_encoding", count: 5 }]);
    // An older library counts none of them: all read as zero.
    const old = htmlCacheView({ daemon_markdown_served: 6 }, "serve-variants");
    expect(old.markdownServedBr + old.markdownServedGzip + old.markdownServedIdentity).toBe(0);
  });

  it("counts stored, served and fall-through, largest first", () => {
    const view = htmlCacheView(
      {
        daemon_html_stored: 5,
        daemon_html_removed: 2,
        daemon_html_removed_on_refusal: 1,
        daemon_markdown_served: 7,
        daemon_markdown_not_modified: 3,
        daemon_markdown_fallthrough_absent: 2,
        daemon_markdown_fallthrough_stale: 9,
        daemon_html_refused_budget: 1,
        daemon_html_refused_vary: 4,
        daemon_html_refused_url_disagree: 2,
        daemon_html_refused_request_header: 3,
      },
      "serve-variants",
    );
    expect(view.state).toBe("reporting");
    expect(view.stored).toBe(5);
    expect(view.markdownServed).toBe(7);
    expect(view.fallthroughs).toEqual([
      { name: "stale", count: 9 },
      { name: "absent", count: 2 },
    ]);
    expect(view.storeRefusals).toEqual([
      { name: "request_header", count: 3 },
      { name: "url_disagree", count: 2 },
      { name: "budget", count: 1 },
    ]);
    // The engine's refusals are not report reasons.
    expect(view.reasons).toEqual([{ name: "vary", count: 4 }]);
    expect(view.servingBlocked).toBe(false);
  });

  it("says serving is blocked now only while the counter rises between polls", () => {
    const stats = { daemon_html_serve_unavailable: 4, daemon_html_evaluated: 4 };
    // First poll: no earlier sample, so it is history.
    const first = htmlCacheView(stats, "serve-variants", null);
    expect(first.servingBlocked).toBe(false);
    expect(first.servingUnavailableTotal).toBe(4);
    // Rising: blocked now.
    expect(htmlCacheView({ ...stats, daemon_html_serve_unavailable: 6 }, "serve-variants", 4).servingBlocked).toBe(true);
    // Flat after the cause was fixed: history only, with the count.
    const flat = htmlCacheView(stats, "serve-variants", 4);
    expect(flat.servingBlocked).toBe(false);
    expect(flat.servingUnavailableTotal).toBe(4);
    expect(htmlCacheView(stats, "report-only", 1).servingBlocked).toBe(false);
    expect(htmlCacheView(stats, "report-only", 1).servingUnavailableTotal).toBe(0);
  });

  it("names the causes, including the optimizer's cache and the module's AgentOptimize", () => {
    expect(HTML_CACHE_TEXT.degradedCauses).toEqual([
      "optimizer library below 1.14",
      "worker not in a markdown mode",
      "worker agent-optimize off",
      "the optimizer's shared cache is not open",
    ]);
    expect(HTML_CACHE_TEXT.agentOptimizeOff).toContain("AgentOptimize off");
    // The intro does not claim storing or serving in every state.
    expect(HTML_CACHE_TEXT.introServe).toContain("where this server");
    expect(HTML_CACHE_TEXT.introServe).toContain("otherwise the numbers are the report");
  });

  it("marks an inferred mode and treats an unknown listed value as unknown", () => {
    expect(htmlCacheView({ daemon_html_stored: 1 }).modeInferred).toBe(true);
    expect(htmlCacheView({}, "serve-variants").modeInferred).toBe(false);
    expect(htmlCacheView({}).modeInferred).toBe(false);
    expect(htmlCacheMode({ config: "Options\n  DaemonHtmlCache (dhc)   serve-cached-html\n" })).toBeNull();
  });

  it("shows exactly the seven warning counters, only when they moved and the cache is on", () => {
    expect(HTML_CACHE_WARNINGS.map(([n]) => n)).toEqual([
      "daemon_html_sidecar_unpaired_stale",
      "daemon_html_epoch_write_failed",
      "daemon_html_purge_remove_failed",
      "daemon_html_refused_url_disagree",
      "daemon_html_breaker_file_unreadable",
      "daemon_html_trip_write_failed",
      "daemon_markdown_transport_conflict",
    ]);
    const stats = { daemon_html_epoch_write_failed: 2, daemon_markdown_transport_conflict: 1 };
    expect(htmlCacheView(stats, "serve-variants").warnings.map((w) => w.name)).toEqual([
      "daemon_html_epoch_write_failed",
      "daemon_markdown_transport_conflict",
    ]);
    expect(htmlCacheView(stats, "off").warnings).toEqual([]);
    expect(htmlCacheView({}, "serve-variants").warnings).toEqual([]);
  });

  it("infers serve-variants from engine counters when the mode is unreadable", () => {
    expect(htmlCacheView({ daemon_html_stored: 1 }).mode).toBe("serve-variants");
    expect(htmlCacheView({}).mode).toBeNull();
  });

  it("describes every counter the module registers for the engine", () => {
    const engine = [
      "stored", "refused_budget", "refused_url_disagree", "refused_request_header", "sidecar_write_failed", "sidecar_unpaired_stale",
      "purge_race_refused", "removed", "removed_on_refusal", "restore_skipped", "epoch_write_failed",
      "breaker_tripped_hit_path", "breaker_tripped_content", "breaker_rearmed", "breaker_rearm_refused",
      "breaker_file_unreadable", "trip_write_failed",
      "purge_remove_failed", "serve_unavailable", "notify_sent", "notify_limited",
    ].map((n) => `daemon_html_${n}`);
    const markdown = [
      "served", "not_modified", "served_without_preference", "transport_conflict", "served_br", "served_gzip",
      "served_identity", "encoded_copy_missing", "encoded_copy_unbound", "compress_demand_sent", "coded_fallback",
    ].map(
      (n) => `daemon_markdown_${n}`,
    );
    const reasons = [
      "fresh", "mode", "auth_request", "cookie_request", "client_no_cache", "needs_validation", "stale",
      "headers_not_reproducible", "sidecar_missing", "purged", "absent", "binding_stale", "parent_stale",
      "method", "range", "cors", "no_transform", "withheld", "skew", "no_acceptable_encoding", "sidecar_unpaired", "url_disagree",
      "request_header", "other",
    ].map((n) => `daemon_markdown_fallthrough_${n}`);
    for (const name of [...engine, ...markdown, ...reasons]) {
      expect(statDescriptionSource(name), name).toBe("exact");
      expect(STAT_DESCRIPTIONS[name]!.length, name).toBeGreaterThan(10);
    }
  });
});

describe("htmlCacheBreakerView", () => {
  const record = (state: string, counter = "none", trip_time_s = 0, generation = "3") => ({
    generation,
    state,
    counter,
    trip_time_s,
  });

  it("shows nothing without an engine, for an armed breaker, or for an answer it cannot read", () => {
    expect(htmlCacheBreakerView({ available: false })).toBeNull();
    expect(htmlCacheBreakerView(null)).toBeNull();
    expect(htmlCacheBreakerView("x")).toBeNull();
    expect(
      htmlCacheBreakerView({ available: true, state: "armed", mode: "serve-cached-html", record: record("armed") }),
    ).toBeNull();
    expect(htmlCacheBreakerView({ available: true, state: "content", record: { generation: 3 } })).toBeNull();
    expect(
      htmlCacheBreakerView({ available: true, state: "content", record: record("content", "x", -1) }),
    ).toBeNull();
  });

  it("names a content trip, its counter, its time, the mode it dropped to and the generation", () => {
    const view = htmlCacheBreakerView({
      available: true,
      persisted: true,
      state: "content",
      mode: "report-only",
      unreadable: false,
      record: record("content", "daemon_html_hit_forbidden_header", 1790000000, "18446744073709551615"),
      write_pending: false,
    });
    expect(view).not.toBeNull();
    expect(view!.state).toBe("content");
    expect(view!.counter).toBe("daemon_html_hit_forbidden_header");
    expect(view!.counterText).toContain("header line");
    expect(view!.since).toBe("2026-09-21 14:13:20 UTC");
    expect(view!.mode).toBe("report-only");
    // A 64-bit generation stays exact: it is a string end to end.
    expect(view!.generation).toBe("18446744073709551615");
    expect(view!.rearmable).toBe(true);
    expect(view!.rearmGeneration).toBe("18446744073709551615");
    expect(view!.rearmTripTimeS).toBe(1790000000);
    expect(HTML_CACHE_BREAKER_TEXT.classes[view!.state]).toContain("nothing is served");
  });

  it("names a hit-path trip, which keeps Markdown serving", () => {
    const view = htmlCacheBreakerView({
      available: true,
      persisted: true,
      state: "hit-path",
      mode: "serve-variants",
      record: record("hit-path", "daemon_html_unexpected_validate", 1790000123, "0"),
    });
    expect(view!.state).toBe("hit-path");
    expect(view!.mode).toBe("serve-variants");
    expect(view!.rearmGeneration).toBe("0");
    expect(HTML_CACHE_BREAKER_TEXT.classes[view!.state]).toContain("Markdown copies still are");
  });

  it("an unreadable record: report-only, re-armed by naming generation 0 and time 0", () => {
    const view = htmlCacheBreakerView({
      available: true,
      persisted: true,
      state: "content",
      mode: "report-only",
      unreadable: true,
      record: record("armed", "none", 0, "7"),
    });
    expect(view!.unreadable).toBe(true);
    expect(view!.counter).toBe("");
    expect(view!.since).toBeNull();
    expect(view!.rearmable).toBe(true);
    expect(view!.rearmGeneration).toBe("0");
    expect(view!.rearmTripTimeS).toBe(0);
  });

  it("a trip not written yet is shown, with nothing to re-arm until it is", () => {
    const view = htmlCacheBreakerView({
      available: true,
      persisted: true,
      state: "content",
      mode: "report-only",
      record: record("armed", "none", 0, "2"),
      write_pending: true,
      pending: record("content", "daemon_html_served_credentialed_refused", 1790000500, "0"),
    });
    expect(view!.writePending).toBe(true);
    expect(view!.counter).toBe("daemon_html_served_credentialed_refused");
    expect(view!.since).toBe("2026-09-21 14:21:40 UTC");
    expect(view!.rearmable).toBe(false);
  });

  it("words the re-arm answer", () => {
    expect(rearmMessage({ success: true, outcome: "rearmed", message: "re-armed: cleared x" })).toBe(
      "re-armed: cleared x",
    );
    expect(rearmMessage({ success: false, outcome: "refused", message: "refused: newer trip" })).toBe(
      "Re-arm failed: refused: newer trip",
    );
    expect(rearmMessage(undefined)).toBe("Re-arm failed");
  });

  it("formats trip times in UTC and refuses non-times", () => {
    expect(breakerTime(0)).toBeNull();
    expect(breakerTime(-1)).toBeNull();
    expect(breakerTime(1.5)).toBeNull();
    expect(breakerTime(1)).toBe("1970-01-01 00:00:01 UTC");
  });
});

describe("the breaker warnings", () => {
  it("warns when the record could not be read or a trip could not be written", () => {
    const view = htmlCacheView(
      { daemon_html_evaluated: 1, daemon_html_breaker_file_unreadable: 1, daemon_html_trip_write_failed: 2 },
      "serve-variants",
    );
    expect(view.warnings.map((w) => w.name)).toEqual(
      expect.arrayContaining(["daemon_html_breaker_file_unreadable", "daemon_html_trip_write_failed"]),
    );
  });
});

describe("breakerWanted", () => {
  it("asks for the breaker by the configured mode alone", () => {
    expect(breakerWanted("serve-variants")).toBe(true);
    // A mode this console does not know (serve-cached-html), or an unread
    // configuration: asked; a server without the leaf shows nothing.
    expect(breakerWanted(null)).toBe(true);
    expect(breakerWanted("off")).toBe(false);
    expect(breakerWanted("report-only")).toBe(false);
  });
});

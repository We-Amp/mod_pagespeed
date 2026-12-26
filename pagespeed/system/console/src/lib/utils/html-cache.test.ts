// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.

import { existsSync, readFileSync } from "node:fs";
import { describe, expect, it } from "vitest";
import { ApiError } from "$lib/api/client";
import { STAT_DESCRIPTIONS, statDescriptionSource } from "../data/stat-descriptions";
import {
  graceText,
  markdownRateText,
  requirementShown,
  isRearmRefusal,
  HTML_CACHE_WARNINGS,
  HTML_CACHE_TEXT,
  CONFIG_RETRY_FIRST_MS,
  CONFIG_RETRY_MAX_MS,
  configRetryDelayMs,
  HTML_CACHE_BREAKER_TEXT,
  HTML_CACHE_GAPS,
  SERVE_GAP_FRESH_S,
  SERVE_GAP_PREFIX,
  breakerTime,
  htmlCacheGaps,
  htmlCacheBreakerView,
  htmlCacheMode,
  htmlCacheSettings,
  htmlCacheVariantsOnly,
  htmlCacheView,
  rearmMessage,
  allHtmlCacheCounters,
  htmlCacheLead,
  htmlCacheStop,
  counterValueText,
  reasonWord,
  servedSplitAgrees,
  settingRows,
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
      { name: "vary", count: 1 },
    ]);
    // Counted at lookups too: listed apart, never under the store total.
    expect(view.lookupReasons).toEqual([{ name: "cookie_request", count: 1 }]);
  });

  it("keeps the store reasons within the Refused total; lookup-counted reasons are listed apart", () => {
    // cookie_request, counted at every lookup it blocks, can outgrow the
    // refusals it sits under.
    const view = htmlCacheView({
      daemon_html_evaluated: 5_000,
      daemon_html_would_store: 1_200,
      daemon_html_refused: 3_800,
      daemon_html_refused_cookie_request: 4_500,
      daemon_html_refused_path: 120,
      daemon_html_refused_auth: 7,
      daemon_html_refused_request_header: 3,
      daemon_html_refused_no_lifetime: 900,
      daemon_html_refused_vary: 40,
    });
    expect(view.reasons.reduce((sum, r) => sum + r.count, 0)).toBeLessThanOrEqual(view.refused);
    // The store table and the line for the lookup-counted reasons add up to Refused.
    expect(view.reasons.reduce((sum, r) => sum + r.count, 0) + view.refusedForLookupReasons).toBe(view.refused);
    expect(view.refusedForLookupReasons).toBe(3_800 - 940);
    expect(view.lookupReasons.map((r) => r.name)).toEqual(["cookie_request", "path", "auth", "request_header"]);
    expect(view.storeRefusals).toEqual([]);
  });

  it("shows the two parts of the no-lifetime refusals in its place", () => {
    const view = htmlCacheView({
      daemon_html_evaluated: 8,
      daemon_html_refused: 8,
      daemon_html_refused_no_lifetime: 6,
      daemon_html_refused_no_lifetime_absent: 5,
      daemon_html_refused_no_lifetime_no_cache: 1,
      daemon_html_refused_vary: 2,
    });
    expect(view.reasons).toEqual([
      { name: "no_lifetime_absent", count: 5 },
      { name: "vary", count: 2 },
      { name: "no_lifetime_no_cache", count: 1 },
    ]);
    // The rows still add up to the refusals.
    expect(view.reasons.reduce((sum, r) => sum + r.count, 0)).toBe(8);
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
    // Not listed: the option is at its default, off.
    expect(htmlCacheMode({ config: "Version: 14: on\n\nOptions\n" })).toBe("off");
    expect(htmlCacheMode(null)).toBeNull();
    expect(htmlCacheMode({ status: "busy" })).toBeNull();
  });

  it("marks the HTML cache experimental and says report-only is quiet without a capable library", () => {
    expect(HTML_CACHE_TEXT.heading).toContain("experimental");
    expect(HTML_CACHE_TEXT.unavailableSince(1)).toBe("1 request could not use serving since the web server started or reloaded");
    expect(HTML_CACHE_TEXT.unavailableSince(1204)).toBe("1,204 requests could not use serving since the web server started or reloaded");
    expect(HTML_CACHE_TEXT.waitingReportOnly).toContain("C API 1.14");
    // The panel cannot tell which server it runs in: Envoy, which never reports, is named.
    expect(HTML_CACHE_TEXT.waitingReportOnly).toContain("on Envoy, which has no HTML cache, it does nothing");
    expect(HTML_CACHE_TEXT.off).toContain("Off (the default)");
    expect(HTML_CACHE_TEXT.off).toContain("Set DaemonHtmlCache report-only to see what could be cached");
    expect(HTML_CACHE_TEXT.off).toContain("(C API 1.14 or newer), report-only counts");
    expect(HTML_CACHE_TEXT.off).toContain("without one it does nothing");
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
      { name: "url_disagree", count: 2 },
      { name: "budget", count: 1 },
    ]);
    expect(view.lookupReasons).toEqual([{ name: "request_header", count: 3 }]);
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
      "optimizer library below 1.15",
      "the optimizer does not derive Markdown copies of stored pages",
      "the optimizer runs with agent optimization off",
      "the optimizer's cache is not open",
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
    expect(htmlCacheMode({ config: "Options\n  DaemonHtmlCache (dhc)   serve-cached-html-v9\n" })).toBeNull();
  });

  it("shows exactly the seventeen warning counters, only when they moved and the cache is on", () => {
    expect(HTML_CACHE_WARNINGS.map(([n]) => n)).toEqual([
      "daemon_html_sidecar_unpaired_stale",
      "daemon_html_epoch_read_failed",
      "daemon_html_epoch_write_failed",
      "daemon_html_purge_remove_failed",
      "daemon_html_refused_url_disagree",
      "daemon_html_hit_recorded",
      "daemon_html_hit_forbidden_header",
      "daemon_html_unexpected_validate",
      "daemon_html_served_credentialed_refused",
      "daemon_html_would_serve_body_differs",
      "daemon_html_invalidate_failed",
      "daemon_html_serve_cached_html_unavailable",
      "daemon_html_breaker_file_unreadable",
      "daemon_html_trip_write_failed",
      "daemon_html_fallthrough_mode",
      "daemon_html_fallthrough_other",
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
      "purge_race_refused", "removed", "removed_on_refusal", "restore_skipped", "epoch_read_failed", "epoch_write_failed",
      "breaker_tripped_hit_path", "breaker_tripped_content", "breaker_rearmed", "breaker_rearm_refused",
      "breaker_file_unreadable", "trip_write_failed",
      "purge_remove_failed", "serve_unavailable", "notify_sent", "notify_limited",
      "refused_auth", "upgrade_restores", "served_credentialed_refused", "serve_cached_html_unavailable",
      "agent_class_c1", "agent_class_c3", "agent_class_c4", "agent_class_c1_not_ready", "agent_class_signature_failed",
      "served_html", "served_html_c1", "served_html_c3", "served_html_markdown_preference", "served_html_unclassed",
      "agent_html_requests", "shadow_sampled", "would_serve_html", "would_serve_body_differs", "fresh_body_changed",
      "hit_recorded", "hit_forbidden_header", "unexpected_validate", "invalidated_unsafe", "invalidate_failed",
      "internal_refused", "internal_stored", "internal_served_html", "restored_stamp_mismatch",
      "fallthrough_legacy_entry", "fallthrough_policy_mismatch", "fallthrough_credentialed", "fallthrough_scope",
      "fallthrough_capped", "fallthrough_conditional", "fallthrough_path",
      "fallthrough_rule_off", "fallthrough_rule_noncanonical", "fallthrough_busy", "refused_rule_off", "refused_rule_noncanonical",
      "removed_rule_off", "rule_positive_ignored",
      ...wouldFallthroughReasons().map((r) => `would_fallthrough_${r}`),
    ].map((n) => `daemon_html_${n}`);
    const markdown = [
      "served", "not_modified", "served_without_preference", "transport_conflict", "served_br", "served_gzip",
      "served_identity", "encoded_copy_missing", "encoded_copy_unbound", "compress_demand_sent", "coded_fallback",
      "internal_served",
    ].map(
      (n) => `daemon_markdown_${n}`,
    );
    const reasons = [
      "fresh", "mode", "auth_request", "cookie_request", "client_no_cache", "needs_validation", "stale",
      "headers_not_reproducible", "sidecar_missing", "purged", "absent", "binding_stale", "parent_stale",
      "method", "range", "cors", "no_transform", "withheld", "skew", "no_acceptable_encoding", "sidecar_unpaired", "url_disagree",
      "request_header", "busy", "other",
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

/** The reasons the module registers under daemon_html_would_fallthrough_, read from its source. */
function wouldFallthroughReasons(): string[] {
  const src = readFileSync(new URL("../../../../../../net/instaweb/rewriter/rewrite_stats.cc", import.meta.url), "utf8");
  const body = src.match(/kDaemonHtmlWouldFallthroughReasons\[\] = \{([^}]*)\}/)?.[1] ?? "";
  const reasons = [...body.replace(/\/\/.*$/gm, "").matchAll(/"(\w+)"/g)].map((m) => m[1]!);
  expect(reasons.length).toBeGreaterThanOrEqual(29);
  return reasons;
}

const cfg = (lines: string) => ({ effective_config: `Version: 15: on\n\nOptions\n${lines}` });

describe("serve-cached-html", () => {
  it("reads the mode serve-cached-html, not as unknown and not as serve-variants", () => {
    expect(htmlCacheMode(cfg("  DaemonHtmlCache (dhc)   serve-cached-html\n"))).toBe("serve-cached-html");
    expect(htmlCacheView({ daemon_html_stored: 1 }, "serve-cached-html").mode).toBe("serve-cached-html");
    expect(htmlCacheView({ daemon_html_stored: 1 }, "serve-cached-html").state).toBe("reporting");
    expect(htmlCacheView({ daemon_html_stored: 1, daemon_html_serve_unavailable: 5 }, "serve-cached-html", 2).servingBlocked).toBe(true);
    expect(htmlCacheView({}, "serve-cached-html").state).toBe("waiting");
  });

  it("infers serve-cached-html from its own counters when the mode is unreadable", () => {
    expect(htmlCacheView({ daemon_html_served_html: 1 }).mode).toBe("serve-cached-html");
    expect(htmlCacheView({ daemon_html_shadow_sampled: 1 }).mode).toBe("serve-cached-html");
  });

  it("reads the settings, with the defaults for what is not listed", () => {
    expect(htmlCacheSettings(cfg("  DaemonHtmlCache (dhc)   serve-cached-html\n"))).toEqual({
      scope: "agents",
      maxAgeS: 3600,
      agentDefaultMaxAgeS: 0,
      credentialed: "anonymous-only",
      ignoreList: true,
      additions: [],
    });
    expect(
      htmlCacheSettings(
        cfg(
          [
            "  DaemonHtmlCache (dhc)   serve-cached-html",
            "  DaemonHtmlCacheServeScope (dhcss)   all",
            "  DaemonHtmlCacheMaxAge (dhcma)   0",
            "  DaemonHtmlCacheAgentDefaultMaxAge (dhcadma)   300",
            "  DaemonHtmlCacheCredentialed (dhccr)   explicit-public",
            "  DaemonHtmlCacheIgnoreCookies (dhcics)   False",
            "  DaemonHtmlCacheIgnoreCookie (dhcic)   cc_consent trk_*",
            "",
          ].join("\n"),
        ),
      ),
    ).toEqual({
      scope: "all",
      maxAgeS: 0,
      agentDefaultMaxAgeS: 300,
      credentialed: "explicit-public",
      ignoreList: false,
      additions: ["cc_consent", "trk_*"],
    });
    expect(htmlCacheSettings(null)).toBeNull();
  });

  it("does not take a value it cannot read as a setting", () => {
    const s = htmlCacheSettings(
      cfg(
        "  DaemonHtmlCacheMaxAge (dhcma)   soon\n  DaemonHtmlCacheServeScope (dhcss)   <b>x</b>\n" +
          "  DaemonHtmlCacheAgentDefaultMaxAge (dhcadma)   -1\n",
      ),
    );
    expect(s?.maxAgeS).toBeNull();
    expect(s?.agentDefaultMaxAgeS).toBeNull();
    expect(s?.scope).toBe("?");
  });

  it("shows the served counts by class, the agent request count and the hit share", () => {
    const v = htmlCacheView(
      {
        daemon_html_served_html: 30,
        daemon_html_served_html_c1: 5,
        daemon_html_served_html_c3: 20,
        daemon_html_served_html_markdown_preference: 3,
        daemon_html_served_html_unclassed: 2,
        daemon_html_agent_html_requests: 40,
      },
      "serve-cached-html",
    );
    expect([v.servedHtml, v.servedHtmlC1, v.servedHtmlC3, v.servedHtmlMarkdownPreference, v.servedHtmlUnclassed]).toEqual([30, 5, 20, 3, 2]);
    expect(v.agentHtmlRequests).toBe(40);
    expect(v.hitSharePercent).toBe(70); // (5 + 20 + 3) / 40: the unclassed 2 are not agents
    expect(htmlCacheView({}, "serve-cached-html").hitSharePercent).toBeNull();
  });

  it("reads the ignore-list switch in the form the server prints, and on and off", () => {
    const sw = (v: string) => htmlCacheSettings(cfg(`  DaemonHtmlCacheIgnoreCookies (dhcics)   ${v}\n`))?.ignoreList;
    expect([sw("True"), sw("False"), sw("on"), sw("off"), sw("maybe")]).toEqual([true, false, true, false, null]);
  });

  it("reads cookie-name additions as a space or comma list, with token characters, without duplicates", () => {
    const s = htmlCacheSettings(cfg("  DaemonHtmlCacheIgnoreCookie (dhcic)   a,b c! a trk_*\n"));
    expect(s?.additions).toEqual(["a", "b", "c!", "trk_*"]);
  });

  it("does not claim variants only while serving is blocked as well", () => {
    const stats = { daemon_html_serve_cached_html_unavailable: 4, daemon_html_serve_unavailable: 9 };
    const both = htmlCacheView(stats, "serve-cached-html", 5, 1);
    expect(both.servingBlocked).toBe(true);
    expect(both.variantsOnlyNow).toBe(false);
    expect(both.variantsOnlyTotal).toBe(0);
  });

  it("shows the shadow share with its sample size, the differing bodies and the would-fall-through reasons", () => {
    const v = htmlCacheView(
      {
        daemon_html_shadow_sampled: 200,
        daemon_html_would_serve_html: 50,
        daemon_html_would_serve_body_differs: 2,
        daemon_html_would_fallthrough_scope: 100,
        daemon_html_would_fallthrough_credentialed: 7,
      },
      "serve-cached-html",
    );
    expect(v.shadowSampled).toBe(200);
    expect(v.wouldServeHtml).toBe(50);
    expect(v.wouldServePercent).toBe(25);
    expect(v.wouldServeBodyDiffers).toBe(2);
    expect(v.wouldFallthroughs).toEqual([
      { name: "scope", count: 100 },
      { name: "credentialed", count: 7 },
    ]);
    expect(v.warnings.map((w) => w.name)).toContain("daemon_html_would_serve_body_differs");
    expect(htmlCacheView({}, "serve-cached-html").wouldServePercent).toBeNull();
  });

  it("lists the new fall-through and refusal reasons", () => {
    const v = htmlCacheView(
      {
        daemon_html_stored: 1,
        daemon_html_fallthrough_scope: 4,
        daemon_html_fallthrough_capped: 3,
        daemon_html_fallthrough_conditional: 2,
        daemon_html_fallthrough_legacy_entry: 1,
        daemon_html_fallthrough_policy_mismatch: 5,
        daemon_html_fallthrough_credentialed: 6,
        daemon_html_fallthrough_path: 1,
        daemon_html_refused: 9,
        daemon_html_refused_cookie_request: 3,
        daemon_html_refused_cookie_echo: 2,
        daemon_html_refused_path: 1,
        daemon_html_refused_auth: 4,
        daemon_html_refused_request_header: 2,
      },
      "serve-cached-html",
    );
    expect(v.htmlFallthroughs.map((r) => r.name)).toEqual([
      "credentialed", "policy_mismatch", "scope", "capped", "conditional", "legacy_entry", "path",
    ]);
    expect(v.reasons.map((r) => r.name)).toEqual(["cookie_echo"]);
    expect(v.lookupReasons.map((r) => r.name)).toEqual(["auth", "cookie_request", "request_header", "path"]);
    expect(v.storeRefusals).toEqual([]);
  });

  it("counts unsafe invalidations and shows a changed body as information, not a warning", () => {
    const v = htmlCacheView({ daemon_html_invalidated_unsafe: 3, daemon_html_fresh_body_changed: 8 }, "serve-cached-html");
    expect(v.invalidatedUnsafe).toBe(3);
    expect(v.freshBodyChanged).toBe(8);
    expect(v.warnings).toEqual([]);
  });

  it("warns on each counter that must stay at zero", () => {
    const names = [
      "daemon_html_hit_recorded",
      "daemon_html_hit_forbidden_header",
      "daemon_html_unexpected_validate",
      "daemon_html_served_credentialed_refused",
      "daemon_html_serve_cached_html_unavailable",
      "daemon_html_invalidate_failed",
    ];
    const v = htmlCacheView(Object.fromEntries(names.map((n) => [n, 1])), "serve-cached-html");
    expect(v.warnings.map((w) => w.name)).toEqual(expect.arrayContaining(names));
    expect(htmlCacheView(Object.fromEntries(names.map((n) => [n, 1])), "off").warnings).toEqual([]);
  });

  it("names the degraded state of a library below 1.15 while the counter rises, then as history", () => {
    const stats = { daemon_html_serve_cached_html_unavailable: 4 };
    expect(htmlCacheVariantsOnly(stats)).toBe(4);
    expect(HTML_CACHE_TEXT.variantsOnly).toBe("Optimizer library below 1.15: nothing is stored or served");
    // No server serves anything below 1.15; the text never claims variants, or names a server.
    expect(HTML_CACHE_TEXT.variantsOnlyIntro).toContain("report-only");
    expect(HTML_CACHE_TEXT.variantsOnlyIntro).toContain("nothing is stored or served");
    expect(HTML_CACHE_TEXT.variantsOnlyHistory).toContain("nothing was stored or served");
    for (const t of [HTML_CACHE_TEXT.variantsOnly, HTML_CACHE_TEXT.variantsOnlyIntro, HTML_CACHE_TEXT.variantsOnlyHistory]) {
      expect(t).not.toMatch(/nginx|Apache|IIS|variants/);
    }
    const rising = htmlCacheView(stats, "serve-cached-html", null, 1);
    expect(rising.variantsOnlyNow).toBe(true);
    const first = htmlCacheView(stats, "serve-cached-html", null, null);
    expect(first.variantsOnlyNow).toBe(false);
    expect(first.variantsOnlyTotal).toBe(4);
    expect(htmlCacheView(stats, "serve-cached-html", null, 4).variantsOnlyNow).toBe(false);
    expect(htmlCacheView(stats, "serve-variants", null, 1).variantsOnlyNow).toBe(false);
  });

  it("holds no body, cookie value, client address or user agent in the view", () => {
    const v = htmlCacheView({ daemon_html_served_html: 1 }, "serve-cached-html", null, null, htmlCacheSettings(cfg("")));
    const keys = Object.keys(v).join(" ").toLowerCase();
    for (const word of ["body", "cookievalue", "address", "useragent", "clientip"]) {
      expect(keys.replace("bodychanged", "").replace("bodydiffers", "")).not.toContain(word);
    }
  });
});

// The module's gap table source. Absent when only the console directory is
// checked out (a CI job whose sparse checkout predates these files): the two
// tests that compare against it are skipped then, as the message-template
// drift test is; test/doctor/serve_gap_tables.py checks the rows as well.
const SERVE_GAPS_H = new URL("../../../../../../pagespeed/system/daemon_html_serve_gaps.h", import.meta.url);
const SERVE_GAPS_CC = new URL("../../../../../../pagespeed/system/daemon_html_serve_gaps.cc", import.meta.url);
const SERVE_GAPS_PRESENT = existsSync(SERVE_GAPS_H) && existsSync(SERVE_GAPS_CC);

describe("htmlCacheGaps", () => {
  const NOW_MS = 1_800_000_000_000;
  const NOW_S = NOW_MS / 1000;
  const gauges = (seen: Record<string, number>) =>
    Object.fromEntries(HTML_CACHE_GAPS.map((g) => [`${SERVE_GAP_PREFIX}${g.code}`, seen[g.code] ?? 0]));

  it("knows nothing from a module without the gauges", () => {
    expect(htmlCacheGaps({ daemon_html_evaluated: 3 }, NOW_MS)).toEqual({ known: false, blocking: [], notes: [] });
  });

  it("names every piece seen recently, in table order, each with its fix", () => {
    const gaps = htmlCacheGaps(
      gauges({ worker_html_mode: NOW_S - 20, module_agent_optimize_off: NOW_S, library_below_1_15: NOW_S - 600 }),
      NOW_MS,
    );
    expect(gaps.known).toBe(true);
    expect(gaps.blocking.map((g) => g.code)).toEqual([
      "library_below_1_15",
      "module_agent_optimize_off",
      "worker_html_mode",
    ]);
    for (const gap of gaps.blocking) expect(gap.fix.endsWith(".")).toBe(true);
    expect(gaps.notes).toEqual([]);
  });

  it("drops a piece not seen for longer than the window: it was fixed", () => {
    const gaps = htmlCacheGaps(gauges({ worker_agent_optimize_off: NOW_S - SERVE_GAP_FRESH_S - 1, worker_html_mode: NOW_S }), NOW_MS);
    expect(gaps.blocking.map((g) => g.code)).toEqual(["worker_html_mode"]);
  });

  it("keeps report-only by choice and a missing LogDir out of the blocking list", () => {
    const gaps = htmlCacheGaps(gauges({ module_report_only: NOW_S, logdir_unset: NOW_S }), NOW_MS);
    expect(gaps.blocking).toEqual([]);
    expect(gaps.notes.map((g) => g.code)).toEqual(["module_report_only", "logdir_unset"]);
  });

  it("names a refused DaemonHtmlCachePolicy line as blocking", () => {
    const gaps = htmlCacheGaps(gauges({ policy_rule_refused: NOW_S }), NOW_MS);
    expect(gaps.blocking.map((g) => g.code)).toEqual(["policy_rule_refused"]);
    expect(gaps.blocking[0]!.fix).toContain("DaemonHtmlCachePolicy");
  });

  it("reads a malformed gauge as not set", () => {
    const gaps = htmlCacheGaps({ ...gauges({}), [`${SERVE_GAP_PREFIX}library_missing`]: "1" }, NOW_MS);
    expect(gaps.known).toBe(true);
    expect(gaps.blocking).toEqual([]);
  });

  it.skipIf(!SERVE_GAPS_PRESENT)("uses the same window as the module (skipped without the module tree)", () => {
    const src = readFileSync(SERVE_GAPS_H, "utf8");
    expect(src).toContain(`kDaemonHtmlServeGapFreshS = ${SERVE_GAP_FRESH_S};`);
  });

  it.skipIf(!SERVE_GAPS_PRESENT)("carries exactly the module rows of the C++ table (skipped without the module tree)", () => {
    const src = readFileSync(SERVE_GAPS_CC, "utf8");
    const table = src.slice(src.indexOf("// BEGIN SERVE GAP TABLE"), src.indexOf("// END SERVE GAP TABLE"));
    const rows = [...table.replace(/"\s*\n\s*"/g, "").matchAll(/\{DaemonHtmlServeGap::k\w+,\s*"(\w+)",\s*k(\w+),\s*(true|false)/g)]
      .filter((m) => m[3] === "true")
      .map((m) => [m[1], m[2]!.toLowerCase()]);
    expect(rows.length).toBeGreaterThanOrEqual(8);
    expect(HTML_CACHE_GAPS.map((g) => [g.code, g.severity])).toEqual(rows);
  });
});

describe("HTML cache page gap list", () => {
  const panel = readFileSync(new URL("../../pages/HtmlCache.svelte", import.meta.url), "utf8");

  it("lists the blocking pieces under the heading, each with its fix", () => {
    expect(HTML_CACHE_TEXT.gapsHeading).toBe("Serving is off because");
    expect(panel).toContain("htmlCacheGaps(variables, stats.timestamp_ms");
    expect(panel).toContain('data-testid="html-cache-gaps"');
    expect(panel).toContain("{gap.what}. {text.gapFix}: {gap.fix}");
  });

  it("shows the generic unavailable text only when no piece is named", () => {
    const unavailable = panel.slice(panel.indexOf('view.state === "unavailable"'));
    expect(unavailable.indexOf("gaps.blocking.length > 0")).toBeLessThan(unavailable.indexOf("text.unavailable"));
  });
});

describe("isRearmRefusal", () => {
  it("is the module's own refusal only: a 403 with its reason text", () => {
    expect(isRearmRefusal(new ApiError(403, "Re-arm is accepted from the server itself only while PublicAdminAccess is on."))).toBe(true);
    expect(isRearmRefusal(new ApiError(403, "cross-origin request refused"))).toBe(false);
    expect(isRearmRefusal(new ApiError(403, "Forbidden"))).toBe(false);
    expect(isRearmRefusal(new ApiError(500, "Re-arm is accepted from the server itself only while PublicAdminAccess is on."))).toBe(false);
    expect(isRearmRefusal(new Error("Re-arm is accepted from the server itself only"))).toBe(false);
  });
});

describe("the HTML cache page's own lines", () => {
  it("leads by mode: serving with the served count, report only, off; the waiting states say it themselves", () => {
    const v = { modeInferred: false };
    expect(htmlCacheLead({ ...v, state: "reporting", mode: "serve-cached-html", pagesServed: 23_903 })).toBe(
      "Serving stored pages. 23,903 pages served from the cache since the web server started or reloaded.",
    );
    expect(htmlCacheLead({ ...v, state: "reporting", mode: "report-only", pagesServed: 0 })).toBe(
      "Report only. Nothing is stored or served; this page shows what would be.",
    );
    expect(htmlCacheLead({ ...v, state: "off", mode: "off", pagesServed: 0 })).toBe("Off.");
    expect(htmlCacheLead({ ...v, state: "waiting", mode: "serve-cached-html", pagesServed: 0 })).toBeNull();
    expect(htmlCacheLead({ ...v, state: "unavailable", mode: "serve-cached-html", pagesServed: 0 })).toBeNull();
    // A mode read from the counters says so.
    expect(htmlCacheLead({ state: "reporting", mode: "serve-cached-html", pagesServed: 3, modeInferred: true })).toBe(
      "Serving stored pages. 3 pages served from the cache since the web server started or reloaded. Mode: serve-cached-html (inferred from the counters).",
    );
  });

  it("never leads with serving while serving is stopped: breaker, below 1.15, blocked, a blocking gap", () => {
    const v = { state: "reporting" as const, mode: "serve-cached-html" as const, pagesServed: 30, modeInferred: false, servingBlocked: false, variantsOnlyNow: false };
    const lead = (stop: ReturnType<typeof htmlCacheStop>) => htmlCacheLead(v, stop);
    const content = { state: "content" as const, unreadable: false };
    expect(htmlCacheStop(v, null, 0)).toBeNull();
    expect(htmlCacheStop(v, content, 1)).toBe("breaker");
    expect(lead(htmlCacheStop(v, content, 0))).toBe(
      "Not serving: the circuit breaker is tripped. 30 pages were served from the cache since the web server started or reloaded.",
    );
    expect(htmlCacheStop({ ...v, variantsOnlyNow: true }, null, 0)).toBe("below-1.15");
    expect(lead("below-1.15")).toMatch(/^Not serving: the optimizer library is older than C API 1\.15\./);
    expect(htmlCacheStop({ ...v, servingBlocked: true }, null, 0)).toBe("blocked");
    expect(lead("blocked")).toMatch(/^Not serving: serving is not active now\./);
    expect(htmlCacheStop(v, null, 2)).toBe("gap");
    expect(htmlCacheLead({ ...v, pagesServed: 0 }, "gap")).toBe("Not serving: a requirement below is not met.");
    // Report only does not serve: nothing to stop.
    expect(htmlCacheStop({ ...v, mode: "report-only" }, content, 1)).toBeNull();
    for (const stop of ["breaker", "gap", "blocked", "below-1.15"] as const) expect(lead(stop)).not.toContain("Serving stored pages");
  });

  it("decides by the breaker's state: a hit-path trip stops stored pages only, and nothing in serve-variants", () => {
    const v = { state: "reporting" as const, mode: "serve-cached-html" as const, pagesServed: 30, modeInferred: false, servingBlocked: false, variantsOnlyNow: false };
    const hitPath = { state: "hit-path" as const, unreadable: false };
    expect(htmlCacheStop(v, hitPath, 0)).toBe("breaker-hit-path");
    expect(htmlCacheLead(v, htmlCacheStop(v, hitPath, 0))).toBe(
      "Not serving stored pages: the circuit breaker is tripped. Markdown copies are still served. 30 pages were served from the cache since the web server started or reloaded.",
    );
    // serve-variants serves Markdown copies only: a hit-path trip changes nothing it does.
    const variants = { ...v, mode: "serve-variants" as const };
    expect(htmlCacheStop(variants, hitPath, 0)).toBeNull();
    expect(htmlCacheStop(variants, { state: "content", unreadable: false }, 0)).toBe("breaker");
    // A record that cannot be read: treated as stopping everything, whatever the state.
    expect(htmlCacheStop(v, { state: "hit-path", unreadable: true }, 0)).toBe("breaker");
    expect(htmlCacheStop(variants, { state: "hit-path", unreadable: true }, 0)).toBe("breaker");
  });

  it("names each reason code in words, and prints an unknown code as it is", () => {
    expect(reasonWord("absent")).toBe("no stored copy");
    // What the counter counts, in the reader's words.
    expect(reasonWord("url")).toBe("address has a query, a fragment, a percent sign or a path parameter, or is an optimized URL");
    expect(reasonWord("capped")).toBe("older than the maximum age");
    expect(reasonWord("nonce_csp")).toBe("page uses a CSP nonce");
    expect(reasonWord("some_new_reason")).toBe("some_new_reason");
    expect(reasonWord("constructor")).toBe("constructor");
  });

  it("shows the settings as rows, durations in a fitting unit", () => {
    const st = { scope: "all", maxAgeS: 3_600, agentDefaultMaxAgeS: 0, credentialed: "anonymous-only", ignoreList: true, additions: ["_ga_x"] };
    expect(settingRows(st, "serve-cached-html")).toEqual([
      { label: "Served to", value: "every request" },
      { label: "Maximum age", value: "1 h" },
      { label: "Lifetime for pages with no caching header (agents only)", value: "off" },
      { label: "Requests with cookies", value: "stored and served only when every cookie is on the ignore list" },
      { label: "Ignore analytics cookies", value: "on" },
      { label: "Cookie names added to the ignore list", value: "_ga_x", code: true },
    ]);
    // Report only: no serving settings; an unknown word is printed as configured.
    const rows = settingRows({ ...st, credentialed: "something-new", additions: [] }, "report-only");
    expect(rows.map((r) => r.label)).toEqual(["Requests with cookies", "Ignore analytics cookies", "Cookie names added to the ignore list"]);
    expect(rows[0]).toEqual({ label: "Requests with cookies", value: "something-new", code: true });
  });

  it("shows the served split by class when it is within read drift of the total", () => {
    const v = { servedHtml: 1_000, servedHtmlC1: 200, servedHtmlC3: 300, servedHtmlMarkdownPreference: 100, servedHtmlUnclassed: 400 };
    expect(servedSplitAgrees(v)).toBe(true);
    // GET and HEAD answers are both in their class: the classes differ from the
    // total only while a counter moves between the reads of one poll.
    expect(servedSplitAgrees({ ...v, servedHtml: 1_008 })).toBe(true);
    expect(servedSplitAgrees({ ...v, servedHtml: 1_200 })).toBe(false);
    expect(servedSplitAgrees({ ...v, servedHtmlC1: 0, servedHtmlC3: 0, servedHtmlMarkdownPreference: 0, servedHtmlUnclassed: 0 })).toBe(false);
  });

  it("prints the counters that hold a time as times, not counts", () => {
    const rows = allHtmlCacheCounters({
      daemon_html_latency_since_ms: Date.UTC(2026, 11, 17, 9, 12),
      daemon_html_serve_gap_logdir_unset: 0,
      daemon_html_stored: 1_789_999_990,
    });
    expect(rows.map((r) => [r.name, r.kind])).toEqual([
      ["daemon_html_latency_since_ms", "ms"],
      ["daemon_html_serve_gap_logdir_unset", "s"],
      ["daemon_html_stored", "count"],
    ]);
    expect(counterValueText(rows[0])).toMatch(/^2026-12-17 \d\d:12$/);
    expect(counterValueText(rows[1])).toBe("never");
    expect(counterValueText(rows[2])).toBe("1,789,999,990");
  });

  it("lists every HTML cache and Markdown counter by name, with what it means, counters with no other reader included", () => {
    const rows = allHtmlCacheCounters({
      daemon_html_stored: 4,
      daemon_html_grace_refresh: 2,
      daemon_html_log_dropped: 0,
      daemon_markdown_served: 6,
      css_filter_total_bytes_saved: 9,
      daemon_html_weird: "x",
    });
    expect(rows.map((r) => r.name)).toEqual(["daemon_html_grace_refresh", "daemon_html_log_dropped", "daemon_html_stored", "daemon_markdown_served"]);
    for (const r of rows) expect(r.meaning.length).toBeGreaterThan(0);
  });
});

describe("requirementShown", () => {
  const v = (mode: "serve-cached-html" | "report-only", pagesServed: number, state: "reporting" | "waiting" = "reporting") => ({ mode, pagesServed, state });
  it("names what serving needs only while it is not shown to be met", () => {
    expect(requirementShown(v("serve-cached-html", 30), null)).toBe(false);
    expect(requirementShown(v("serve-cached-html", 0), null)).toBe(true);
    expect(requirementShown(v("serve-cached-html", 30), "below-1.15")).toBe(true);
    expect(requirementShown(v("serve-cached-html", 30, "waiting"), null)).toBe(true);
    expect(requirementShown(v("report-only", 0), null)).toBe(false);
  });
});

describe("markdownRateText", () => {
  const zero = { hit: 0, missNoCopy: 0, missNoPage: 0, missStalePage: 0, excluded: 0, unmapped: 0 };
  it("says nothing before any unconditional Markdown request", () => {
    expect(markdownRateText(zero)).toBeNull();
  });
  it("rates hits over the requests the cache could answer; ruled-out requests stand apart", () => {
    expect(markdownRateText({ ...zero, hit: 3, missNoPage: 1, excluded: 2 })).toBe(
      "3 of 4 (75%); missed: no stored page 1; 2 more ruled out by the request or the configuration, not counted in the rate. Requests without If-None-Match or If-Modified-Since only, since the web server started or reloaded.",
    );
  });
  it("never rounds a hit to 0% or a miss to 100%", () => {
    expect(markdownRateText({ ...zero, hit: 1, missNoCopy: 400 })).toContain("1 of 401 (under 1%)");
    expect(markdownRateText({ ...zero, hit: 400, missStalePage: 1 })).toContain("400 of 401 (over 99%)");
  });
  it("only ruled-out or unmapped requests: no rate", () => {
    expect(markdownRateText({ ...zero, excluded: 5, unmapped: 1 })).toBe(
      "5 ruled out by the request or the configuration, not counted in the rate; 1 with a reason this module has no bucket for. Requests without If-None-Match or If-Modified-Since only, since the web server started or reloaded.",
    );
  });
});

describe("graceText", () => {
  it("says the grace window's serves and refreshes, singular and plural", () => {
    expect(graceText({ servedStaleGraceHtml: 0, servedStaleGraceMarkdown: 0, graceRefresh: 0 })).toBeNull();
    expect(graceText({ servedStaleGraceHtml: 1, servedStaleGraceMarkdown: 2, graceRefresh: 1 })).toBe(
      "1 page and 2 Markdown copies; 1 refresh sent to the origin to store them again.",
    );
  });
});


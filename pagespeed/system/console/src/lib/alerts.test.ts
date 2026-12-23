// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.

import { describe, expect, it } from "vitest";
import type { DaemonHealthResponse, DaemonStatsResponse } from "$lib/api/types";
import { EMPTY_MESSAGE_TEXT, type MessageGroup } from "$lib/utils/message-groups";
import { createAckStore, memoryAckStore } from "$lib/utils/finding-acks";
import { formatClock, formatLocalDateTime } from "$lib/utils/format";
import { messageTemplate } from "$lib/utils/message-template";
import { VOLUME_GRACE_MS, VOLUME_PROBLEM, VOLUME_STALE_MS } from "$lib/utils/optimizer-volume";
import { WARMUP_MS } from "$lib/utils/since";
import {
  ALERT_RULES,
  AlertTracker,
  MAX_HISTORY,
  RATE_ALERT_HOLD_MS,
  THREADS_BUSY_SUSTAIN_MS,
  RATE_ALERT_HOLD_SLOW_MS,
  SEED_WINDOW_MS,
  SEEDED_COUNTERS,
  VOLUME_WINDOW_MS,
  failedChecks,
  healthSummary,
  num,
  rankAlerts,
  type ActiveAlert,
  type AlertRule,
  type AlertSeverity,
  type AlertSnapshot,
} from "./alerts";

const T0 = 1_000_000;

function snap(over: Partial<AlertSnapshot> = {}): AlertSnapshot {
  return {
    module: { num_resource_fetch_failures: 0 },
    daemon: "ok",
    health: {
      status: "ok",
      ready: true,
      version: "2.0.41",
      checks: { cache_configured: { pass: true }, cache_open: { pass: true } },
      browser: { enabled: true, chrome_running: true },
      connections: { active: 1, max: 32 },
    },
    daemonStats: {
      errors: { total: 0, origin_misconfiguration: 0 },
      alternates: { write_failures: 0, writes: 10 },
      thread_pool: { inflight: 0, size: 2 },
      connections: { active: 1, max: 32 },
    },
    daemonStatsUnsupported: false,
    belowFloor: false,
    ...over,
  };
}

/** A healthy snapshot with some daemon-stats blocks replaced. */
function withStats(patch: Record<string, unknown>): AlertSnapshot {
  const base = snap();
  return snap({ daemonStats: { ...base.daemonStats, ...patch } as DaemonStatsResponse });
}

const errors = (total: number, origin = 0) =>
  withStats({ errors: { total, origin_misconfiguration: origin } });
const ids = (alerts: ActiveAlert[]) => alerts.map((a) => a.id);
const absent = (daemon: AlertSnapshot["daemon"]) =>
  snap({ daemon, health: null, daemonStats: null });

describe("ALERT_RULES", () => {
  it("has unique ids and a label, severity, kind and fix on every rule", () => {
    const seen = new Set<string>();
    for (const rule of ALERT_RULES) {
      expect(seen.has(rule.id)).toBe(false);
      seen.add(rule.id);
      expect(rule.id).toMatch(/^[a-z][a-z0-9-]{0,63}$/);
      expect(rule.label.length).toBeGreaterThan(0);
      expect(["error", "warning", "info"]).toContain(rule.severity);
      expect(["rate", "state"]).toContain(rule.kind);
      expect(rule.fix.length, rule.id).toBeGreaterThan(0);
      if (rule.doc !== undefined) expect(rule.doc).toMatch(/^https:\/\/modpagespeed\.com\/docs\//);
    }
    expect(seen.size).toBe(21);
  });

  it("fix texts name the pages the sidebar has", () => {
    for (const rule of ALERT_RULES) {
      expect(rule.fix, rule.id).not.toMatch(/Daemon status|Optimizer Logs|\bMessages\b/i);
    }
    const fix = (id: string) => ALERT_RULES.find((r) => r.id === id)?.fix;
    expect(fix("daemon-check-failed")).toBe("Optimizer status shows each check; the optimizer log usually names the cause.");
    expect(fix("error-rate")).toBe("Logs (the optimizer's entries) lists the errors; most name the URL and the step that failed.");
    expect(fix("fetch-failures")).toBe("Check that the web server itself can reach the origin for these URLs, and that they are sent with caching headers that allow storing them; Logs lists them.");
    expect(fix("recent-warnings")).toBe("See Logs, grouped by kind. Kinds that need action get their own finding.");
  });
});

describe("num", () => {
  it("reads a finite number at a dotted path", () => {
    expect(num({ a: { b: 3 } }, "a.b")).toBe(3);
    expect(num({ flat_name: 2 }, "flat_name")).toBe(2);
  });
  it("is undefined for missing, non-numeric, non-finite or non-object inputs", () => {
    expect(num(null, "a")).toBeUndefined();
    expect(num({ a: "3" }, "a")).toBeUndefined();
    expect(num({ a: Number.NaN }, "a")).toBeUndefined();
    expect(num({ a: [1] }, "a.0")).toBeUndefined();
    expect(num("text", "length")).toBeUndefined();
  });
});

describe("AlertTracker", () => {
  it("raises nothing for a healthy optimizer and module", () => {
    const t = new AlertTracker();
    expect(t.evaluate(snap(), T0)).toEqual([]);
    expect(t.evaluate(snap(), T0 + 5000)).toEqual([]);
  });

  it("never fires a rate rule on the first sample", () => {
    const t = new AlertTracker();
    expect(ids(t.evaluate(errors(5), T0))).toEqual([]);
  });

  it("fires error-rate when optimizer errors increase between samples", () => {
    const t = new AlertTracker();
    t.evaluate(errors(1), T0);
    const out = t.evaluate(errors(4), T0 + 5000);
    expect(ids(out)).toEqual(["error-rate"]);
    expect(out[0].message).toBe("The optimizer reported 3 new errors (4 since it started).");
    expect(out[0].severity).toBe("warning");
    expect(out[0].since).toBe(T0 + 5000);
  });

  it("holds a rate alert for the hold window after the last increase, then clears it", () => {
    const t = new AlertTracker();
    t.evaluate(errors(1), T0);
    t.evaluate(errors(2), T0 + 5000);
    expect(ids(t.evaluate(errors(2), T0 + 5000 + RATE_ALERT_HOLD_MS - 1))).toEqual(["error-rate"]);
    expect(ids(t.evaluate(errors(2), T0 + 5000 + RATE_ALERT_HOLD_MS))).toEqual([]);
  });

  it("a counter that went backwards (restart) is not an increase", () => {
    const t = new AlertTracker();
    t.evaluate(errors(10), T0);
    expect(ids(t.evaluate(errors(2), T0 + 5000))).toEqual([]);
    expect(ids(t.evaluate(errors(3), T0 + 10000))).toEqual(["error-rate"]);
  });

  it("write failures are an error and rank before warnings", () => {
    const t = new AlertTracker();
    t.evaluate(withStats({ alternates: { write_failures: 0 }, errors: { total: 0, origin_misconfiguration: 1 } }), T0);
    const out = t.evaluate(
      withStats({ alternates: { write_failures: 2 }, errors: { total: 0, origin_misconfiguration: 1 } }),
      T0 + 5000,
    );
    expect(ids(out)).toEqual(["write-failures", "origin-misconfiguration"]);
    expect(out[0].severity).toBe("error");
    expect(out[0].message).toContain("could not write 2 optimized variants (2 since it started)");
  });

  it("the connections finding names the management API, not dropped notifications or a limit to raise", () => {
    const [alert] = new AlertTracker().evaluate(withStats({ connections: { active: 30, max: 32 } }), T0);
    expect(alert.message).toContain("management API");
    expect(alert.message).not.toContain("notifications");
    expect(alert.fix).toContain("management API");
    expect(alert.fix).not.toMatch(/raise/i);
  });

  it("state rules: origin, threads, connections, browser", () => {
    const cases: Array<[AlertSnapshot, string]> = [
      [errors(0, 3), "origin-misconfiguration"],
      [withStats({ connections: { active: 30, max: 32 } }), "connection-saturation"],
      [snap({ health: { status: "ok", ready: true, browser: { enabled: true, chrome_running: false } } }), "browser-stopped"],
    ];
    for (const [s, id] of cases) {
      expect(ids(new AlertTracker().evaluate(s, T0))).toEqual([id]);
    }
    // Boundaries that must stay quiet.
    expect(ids(new AlertTracker().evaluate(withStats({ thread_pool: { inflight: 0, size: 0 } }), T0))).toEqual([]);
    expect(ids(new AlertTracker().evaluate(withStats({ connections: { active: 28, max: 32 } }), T0))).toEqual([]);
    expect(ids(new AlertTracker().evaluate(withStats({ connections: { active: 0, max: 0 } }), T0))).toEqual([]);
    expect(
      ids(new AlertTracker().evaluate(snap({ health: { status: "ok", browser: { enabled: false, chrome_running: false } } }), T0)),
    ).toEqual([]);
  });

  it("busy optimizer threads are a finding only once they stayed busy at every sample for 3 minutes", () => {
    const busy = withStats({ thread_pool: { inflight: 30, size: 2 } });
    const idle = withStats({ thread_pool: { inflight: 1, size: 2 } });
    const t = new AlertTracker();
    // Busy at every 5 s sample from `start` up to and including `end`.
    const busyEvery5s = (start: number, end: number) => {
      let out: ReturnType<AlertTracker["evaluate"]> = [];
      for (let at = start; at <= end; at += 5000) out = t.evaluate(busy, at);
      return out;
    };
    // A burst: busy for two minutes, then not.
    expect(ids(busyEvery5s(T0, T0 + 2 * 60_000))).toEqual([]);
    expect(ids(t.evaluate(idle, T0 + 2 * 60_000 + 5000))).toEqual([]);
    // Busy again: the 3 minutes count from here.
    const from = T0 + 3 * 60_000;
    expect(ids(busyEvery5s(from, from + THREADS_BUSY_SUSTAIN_MS - 5000))).toEqual([]);
    expect(ids(t.evaluate(busy, from + THREADS_BUSY_SUSTAIN_MS - 1))).toEqual([]);
    const out = t.evaluate(busy, from + THREADS_BUSY_SUSTAIN_MS);
    expect(ids(out)).toEqual(["thread-saturation"]);
    expect(out[0].message).toBe(
      "All 2 optimizer threads were busy at every check for 3 min or more (30 in progress now); new work waits until current jobs finish.",
    );
    expect(out[0].since).toBe(from);
    // A sample without the figures does not end it; an idle one does.
    expect(ids(t.evaluate(snap({ daemonStats: {} }), from + THREADS_BUSY_SUSTAIN_MS + 5000))).toEqual(["thread-saturation"]);
    expect(ids(t.evaluate(idle, from + THREADS_BUSY_SUSTAIN_MS + 10_000))).toEqual([]);
  });

  it("two busy samples with a gap between them are no 3 minutes of busy threads", () => {
    const busy = withStats({ thread_pool: { inflight: 30, size: 2 } });
    // Busy, then the tab is hidden for 10 minutes, then busy again on return.
    const t = new AlertTracker();
    expect(ids(t.evaluate(busy, T0))).toEqual([]);
    expect(ids(t.evaluate(busy, T0 + 10 * 60_000))).toEqual([]);
    // The hold counts from the sample after the gap.
    for (let at = T0 + 10 * 60_000 + 5000; at < T0 + 13 * 60_000; at += 5000) expect(ids(t.evaluate(busy, at))).toEqual([]);
    expect(ids(t.evaluate(busy, T0 + 13 * 60_000))).toEqual(["thread-saturation"]);
    // The shell's 30 s samples: a gap of two of them still counts as busy throughout.
    const slow = new AlertTracker();
    for (let at = T0; at <= T0 + 3 * 60_000; at += 60_000) slow.evaluate(busy, at, RATE_ALERT_HOLD_SLOW_MS, 30_000);
    expect(ids(slow.visible())).toEqual(["thread-saturation"]);
  });

  it("opening Overview keeps a shown busy-threads finding: the gap allowed is the slower cadence's, whatever the page", () => {
    const busy = withStats({ thread_pool: { inflight: 30, size: 2 } });
    const t = new AlertTracker();
    // The shell's 30 s samples for 3 minutes: the finding is shown.
    for (let at = T0; at <= T0 + 3 * 60_000; at += 30_000) t.evaluate(busy, at, RATE_ALERT_HOLD_SLOW_MS, 30_000);
    expect(ids(t.visible())).toEqual(["thread-saturation"]);
    // Overview opens 20 s after the shell's last sample and reads at once, on its 5 s cadence: still shown.
    const opened = T0 + 3 * 60_000 + 20_000;
    expect(ids(t.evaluate(busy, opened, RATE_ALERT_HOLD_MS, 5_000))).toEqual(["thread-saturation"]);
    expect(ids(t.evaluate(busy, opened + 5_000, RATE_ALERT_HOLD_MS, 5_000))).toEqual(["thread-saturation"]);
    // Overview's reads that take long (16 s apart) still add up to 3 minutes.
    const slowReads = new AlertTracker();
    for (let at = T0; at <= T0 + 6 * 60_000; at += 16_000) slowReads.evaluate(busy, at, RATE_ALERT_HOLD_MS, 5_000);
    expect(ids(slowReads.visible())).toEqual(["thread-saturation"]);
  });

  it("samples without the figures are not busy: one busy sample and 3 minutes of unreadable statistics are no finding", () => {
    const busy = withStats({ thread_pool: { inflight: 30, size: 2 } });
    const t = new AlertTracker();
    expect(ids(t.evaluate(busy, T0))).toEqual([]);
    for (let at = T0 + 5000; at <= T0 + 4 * 60_000; at += 5000) expect(ids(t.evaluate(snap({ daemonStats: {} }), at))).toEqual([]);
    // Busy again after the unreadable stretch: the hold starts over.
    expect(ids(t.evaluate(busy, T0 + 4 * 60_000 + 5000))).toEqual([]);
  });

  it("names a failing health check and links to Optimizer status", () => {
    const out = new AlertTracker().evaluate(
      snap({ health: { status: "ok", checks: { cache_configured: { pass: true }, cache_open: { pass: false } } } }),
      T0,
    );
    expect(ids(out)).toEqual(["daemon-check-failed"]);
    expect(out[0].label).toBe("Optimizer health check failing");
    expect(out[0].message).toBe("Failing check: Cache open.");
    expect(out[0].link).toBe("#/optimizer");
  });

  it("missing or malformed daemon blocks: silent, no throw", () => {
    const t = new AlertTracker();
    expect(() => t.evaluate(snap({ health: {}, daemonStats: {} }), T0)).not.toThrow();
    expect(ids(t.evaluate(snap({ health: {}, daemonStats: {} }), T0 + 5000))).toEqual([]);
    const junk = snap({
      health: { checks: "all good" as unknown as Record<string, unknown>, browser: "on" as unknown as { enabled?: boolean } },
      daemonStats: { errors: "none", thread_pool: { inflight: "2", size: 2 }, connections: null } as unknown as AlertSnapshot["daemonStats"],
    });
    expect(ids(t.evaluate(junk, T0 + 10000))).toEqual([]);
  });

  it("daemon unreachable raises one warning; the daemon-derived rules are silent", () => {
    const out = new AlertTracker().evaluate(absent("unreachable"), T0);
    expect(ids(out)).toEqual(["daemon-unreachable"]);
    expect(out[0].link).toBe("#/optimizer");
  });

  it("a server without an optimizer (not configured) raises nothing", () => {
    expect(new AlertTracker().evaluate(absent("not-configured"), T0)).toEqual([]);
  });

  it("below the floor: an optimizer too old for this console raises the update warning", () => {
    expect(ids(new AlertTracker().evaluate(absent("unsupported"), T0))).toEqual(["daemon-outdated"]);
    const out = new AlertTracker().evaluate(snap({ daemonStats: null, daemonStatsUnsupported: true }), T0);
    expect(ids(out)).toEqual(["daemon-outdated"]);
    expect(out[0].message).toContain("(2.0.41) does not provide");
  });

  it("below the floor by version: the same warning, naming the version", () => {
    const old = snap({ belowFloor: true, health: { status: "ok", ready: true, version: "2.0.3" } });
    const out = new AlertTracker().evaluate(old, T0);
    expect(ids(out)).toEqual(["daemon-outdated"]);
    expect(out[0].message).toContain("(2.0.3) is older than the oldest this console supports");
  });

  it("module fetch failures fire on an increase and link to the module's Logs", () => {
    const t = new AlertTracker();
    t.evaluate(snap({ module: { num_resource_fetch_failures: 1 } }), T0);
    const out = t.evaluate(snap({ module: { num_resource_fetch_failures: 3 } }), T0 + 5000);
    expect(ids(out)).toEqual(["fetch-failures"]);
    expect(out[0].link).toBe("#/logs?source=module&level=warning");
    // A scope whose statistics do not report the counter stays silent.
    const u = new AlertTracker();
    u.evaluate(snap({ module: {} }), T0);
    expect(ids(u.evaluate(snap({ module: {} }), T0 + 5000))).toEqual([]);
    u.evaluate(snap({ module: null }), T0 + 10000);
    expect(ids(u.evaluate(snap({ module: null }), T0 + 15000))).toEqual([]);
  });

  it("keeps the first firing time while an alert keeps firing", () => {
    const t = new AlertTracker();
    t.evaluate(errors(0, 1), T0);
    const out = t.evaluate(errors(0, 2), T0 + 5000);
    expect(out[0].since).toBe(T0);
    expect(out[0].message).toContain("2 compressed origin responses");
  });

  it("acknowledgement hides an alert while its condition holds and re-arms after it clears", () => {
    const t = new AlertTracker();
    expect(ids(t.evaluate(errors(0, 2), T0))).toEqual(["origin-misconfiguration"]);
    t.acknowledge("origin-misconfiguration");
    expect(t.visible()).toEqual([]);
    expect(ids(t.evaluate(errors(0, 2), T0 + 5000))).toEqual([]);
    expect(ids(t.evaluate(errors(0, 0), T0 + 10000))).toEqual([]);
    expect(ids(t.evaluate(errors(0, 2), T0 + 15000))).toEqual(["origin-misconfiguration"]);
  });

  it("a firing state alert survives a sample where its check is undefined, without resetting its since", () => {
    const t = new AlertTracker();
    const first = t.evaluate(absent("unreachable"), T0);
    expect(ids(first)).toEqual(["daemon-unreachable"]);
    const since = first[0].since;
    // A fully transient sample: the rule's own check returns undefined.
    const blip = t.evaluate(absent("transient"), T0 + 5000);
    expect(ids(blip)).toEqual(["daemon-unreachable"]);
    expect(blip[0].since).toBe(since);
    const again = t.evaluate(absent("unreachable"), T0 + 10000);
    expect(ids(again)).toEqual(["daemon-unreachable"]);
    expect(again[0].since).toBe(since);
  });

  it("a firing alert survives a carried-forward sample", () => {
    // A stats-only 429 makes the overview re-use the previous statistics block
    // (toSnapshot's carry-forward): the same block evaluated again must
    // keep a firing, non-dismissed state alert up, and rate rules see no rise.
    const t = new AlertTracker();
    const first = errors(4, 2);
    t.evaluate(errors(1, 2), T0);
    expect(ids(t.evaluate(first, T0 + 5000))).toEqual(["error-rate", "origin-misconfiguration"]);
    const carried: AlertSnapshot = { ...first, module: { num_resource_fetch_failures: 0 } };
    expect(ids(t.evaluate(carried, T0 + 5000 + RATE_ALERT_HOLD_MS))).toEqual(["origin-misconfiguration"]);
  });

  it("transient samples raise nothing and keep acknowledgements", () => {
    const t = new AlertTracker();
    t.evaluate(errors(0, 2), T0);
    t.acknowledge("origin-misconfiguration");
    expect(t.evaluate(absent("transient"), T0 + 5000)).toEqual([]);
    expect(ids(t.evaluate(errors(0, 2), T0 + 10000))).toEqual([]);
  });

  it("an outage is not bridged by rate rules", () => {
    const t = new AlertTracker();
    t.evaluate(errors(1), T0);
    expect(ids(t.evaluate(absent("unreachable"), T0 + 5000))).toEqual(["daemon-unreachable"]);
    expect(ids(t.evaluate(errors(5), T0 + 10000))).toEqual([]);
    expect(ids(t.evaluate(errors(6), T0 + 15000))).toEqual(["error-rate"]);
  });

  it("resetBaseline makes the next sample a baseline", () => {
    const t = new AlertTracker();
    t.evaluate(errors(1), T0);
    t.resetBaseline();
    expect(ids(t.evaluate(errors(9), T0 + 5000))).toEqual([]);
  });
});

describe("failedChecks", () => {
  it("lists checks that report pass:false or false", () => {
    expect(failedChecks({ checks: { a: { pass: true }, b: { pass: false }, c: false } })).toEqual(["b", "c"]);
    expect(failedChecks({})).toEqual([]);
    expect(failedChecks(null)).toEqual([]);
  });
});

describe("rankAlerts", () => {
  const a = (id: string, severity: "error" | "warning"): ActiveAlert => ({ id, label: id, severity, message: id, fix: "", details: [], since: 0 });
  it("puts errors first and keeps rule order within a severity", () => {
    expect(ids(rankAlerts([a("w1", "warning"), a("e1", "error"), a("w2", "warning"), a("e2", "error")]))).toEqual([
      "e1",
      "e2",
      "w1",
      "w2",
    ]);
  });
});

describe("healthSummary", () => {
  const a = (severity: AlertSeverity): ActiveAlert => ({
    id: severity,
    label: "x",
    severity,
    message: "x",
    fix: "",
    details: [],
    since: 0,
  });
  const warnings = (count: number, withErrors = false): ActiveAlert => ({
    ...a("info"),
    id: "recent-warnings",
    count,
    countNoun: withErrors ? { one: "warning or error", many: "warnings and errors" } : { one: "warning", many: "warnings" },
  });
  it("counts only what needs action as findings; info items are notes", () => {
    expect(healthSummary([], true)).toEqual({ text: "Nothing needs action", level: "healthy" });
    expect(healthSummary([], true, [a("warning"), a("error")])).toEqual({ text: "Nothing needs action · 2 acknowledged", level: "healthy" });
    expect(healthSummary([], false)).toEqual({ text: "Module statistics unavailable", level: "warning" });
    expect(healthSummary([a("warning")], true)).toEqual({ text: "1 finding needs action", level: "warning" });
    expect(healthSummary([a("warning"), a("error")], true)).toEqual({ text: "2 findings need action", level: "error" });
    // A healthy server with two notes: nothing needs action.
    expect(healthSummary([a("info")], true)).toEqual({ text: "Nothing needs action · 1 note", level: "info" });
    expect(healthSummary([a("info"), a("info")], true)).toEqual({ text: "Nothing needs action · 2 notes", level: "info" });
    expect(healthSummary([a("error"), a("info"), a("info")], true, [a("warning")])).toEqual({
      text: "1 finding needs action · 2 notes · 1 acknowledged",
      level: "error",
    });
  });

  it("states the recent-warning count whenever that finding is present, listed or acknowledged", () => {
    expect(healthSummary([warnings(15)], true)).toEqual({ text: "Nothing needs action · 1 note · 15 warnings in the last 15 min", level: "info" });
    expect(healthSummary([a("error"), a("warning"), warnings(15)], true).text).toBe(
      "2 findings need action · 1 note · 15 warnings in the last 15 min",
    );
    expect(healthSummary([], true, [warnings(15)])).toEqual({
      text: "Nothing needs action · 15 warnings in the last 15 min · 1 acknowledged",
      level: "healthy",
    });
    expect(healthSummary([a("warning")], true, [warnings(1)]).text).toBe(
      "1 finding needs action · 1 warning in the last 15 min · 1 acknowledged",
    );
  });

  it("says warnings and errors when the recent count includes errors", () => {
    expect(healthSummary([warnings(14, true)], true).text).toBe("Nothing needs action · 1 note · 14 warnings and errors in the last 15 min");
    expect(healthSummary([], true, [warnings(1, true)]).text).toBe(
      "Nothing needs action · 1 warning or error in the last 15 min · 1 acknowledged",
    );
  });

  it("never says 'Nothing needs action' when the module log could not be read", () => {
    expect(healthSummary([], true, [], true)).toEqual({
      text: "Findings unavailable: the module log could not be read",
      level: "info",
    });
    expect(healthSummary([], false, [], true)).toEqual({ text: "Module statistics unavailable", level: "warning" });
    // Findings that did fire are still counted.
    expect(healthSummary([a("warning")], true, [], true)).toEqual({ text: "1 finding needs action", level: "warning" });
  });
});

describe("optimizer error alert deep link", () => {
  it("the Optimizer errors rule links to the error-filtered optimizer Logs", () => {
    expect(ALERT_RULES.find((r) => r.id === "error-rate")?.link).toBe("#/logs?source=optimizer&level=error");
  });
});

// ── Findings (named rules) ─────────────────────────────────────────────

// A realistic epoch, so start times well before it stay positive.
const T1 = 1_790_000_000_000;

const ACL =
  "mod_pagespeed: admin handler 'pagespeed_global_admin' received request from N.N.N.N; intended for loopback. " +
  "Restrict access at the web-server layer (Apache: <Location> Require local; nginx: allow N.N.N.N; deny all; " +
  "IIS: InfoUrlsLocalOnly). See URL";
const VOLUME =
  "in-place optimization is OFF: the optimizer worker publishes cache directory generation N (cache_dir_generation) " +
  "and this module is built for generation N. The two cache layouts share nothing; nothing was opened and nothing " +
  "was created. Install a module and optimizer package pair that agree.";
const OPEN_FAILED =
  "nothing will be recorded for in-place optimization: cannot open the optimizer worker's cache volume at " +
  "/var/cache/pagespeed-optimizer/vN: permission denied (attempt N of N)";

const group = (template: string, over: Partial<MessageGroup> = {}): MessageGroup => ({
  level: "warning",
  template,
  count: 1,
  recent: 0,
  lastMs: T1 - 60_000,
  ...over,
});
const withLog = (groups: MessageGroup[], over: Partial<AlertSnapshot> = {}): AlertSnapshot =>
  snap({ at: T1, messages: { groups, source: "module", truncated: false }, ...over });

describe("findings from the module's message log", () => {
  it("admin-exposed: the exposure warning anywhere in the retained log, with its fix and documentation", () => {
    const out = new AlertTracker().evaluate(withLog([group(ACL)]), T1);
    expect(ids(out)).toEqual(["admin-exposed"]);
    expect(out[0].severity).toBe("warning");
    expect(out[0].message).toBe(
      `An admin page was requested from an address other than this server itself (last at ${formatClock(T1 - 60_000)}).`,
    );
    expect(out[0].fix).toContain("Restrict the admin paths");
    expect(out[0].snippets?.apache).toContain("Require local");
    expect(out[0].doc).toBe("https://modpagespeed.com/docs/admin-console/#access-control");
    expect(out[0].link).toBe("#/logs?source=module&level=warning");
    expect(out[0].details).toEqual([]);
  });

  // The module's warning, as it logs it, for a given handler and client address.
  const exposureLine = (handler: string, client: string): string =>
    `mod_pagespeed: admin handler '${handler}' received request from ${client}; intended for loopback. ` +
    "Restrict access at the web-server layer (Apache: <Location> Require local; nginx: allow 127.0.0.1; deny all; " +
    "IIS: InfoUrlsLocalOnly). See https://www.modpagespeed.com/1.1/docs/admin-console/#url-path-acls-are-brittle";

  it("admin-exposed: an IPv6 client address and the other admin handler raise it too", () => {
    for (const line of [
      exposureLine("pagespeed_global_admin", "::1"),
      exposureLine("pagespeed_global_admin", "2001:db8::1"),
      exposureLine("pagespeed_admin", "172.18.0.4"),
      exposureLine("pagespeed_admin", "fe80::1ff:fe23:4567:890a"),
      exposureLine("(unknown)", "(unknown)"),
    ]) {
      const out = new AlertTracker().evaluate(withLog([group(messageTemplate(line))]), T1);
      expect(ids(out), line).toEqual(["admin-exposed"]);
    }
    const error = new AlertTracker().evaluate(withLog([group(ACL, { level: "error" })]), T1);
    expect(ids(error)).toEqual(["admin-exposed"]);
  });

  it("admin-exposed: only the module's own warning, never other text that holds both phrases", () => {
    const quiet = (g: MessageGroup): void => {
      expect(ids(new AlertTracker().evaluate(withLog([g]), T1)), g.template).toEqual([]);
    };
    // The same text at Info level is not the module's warning.
    quiet(group(ACL, { level: "info" }));
    // Both phrases, but not the module's fixed text.
    quiet(group("Fetch of URL failed: received request from N.N.N.N; intended for loopback."));
    quiet(group("upstream said: mod_pagespeed: admin handler 'x' received request from N; intended for loopback."));
    // The phrases out of order.
    quiet(group("mod_pagespeed: admin handler 'x' intended for loopback; received request from N.N.N.N"));
  });

  const PUBLIC_LINE = "mod_pagespeed: This console is public by configuration (PublicAdminAccess on).";

  it("admin-public: the configured-public line is an info finding that replaces the exposure warning", () => {
    const out = new AlertTracker().evaluate(withLog([group(PUBLIC_LINE, { level: "info" })]), T1);
    expect(ids(out)).toEqual(["admin-public"]);
    expect(out[0].severity).toBe("info");
    expect(out[0].message).toBe("PublicAdminAccess is on, so anyone who can reach this address can open the console.");
    expect(out[0].fix).toBe("Nothing to do if that is intended.");
    // The message says something the label does not (it repeated the label before).
    expect(out[0].message).not.toContain(out[0].label);
    // A warning logged before the option was turned on does not raise the exposure finding beside it.
    const both = new AlertTracker().evaluate(withLog([group(ACL), group(PUBLIC_LINE, { level: "info" })]), T1);
    expect(ids(both)).toEqual(["admin-public"]);
  });

  it("admin-public: only the module's own info line", () => {
    const quiet = (g: MessageGroup): void => {
      expect(ids(new AlertTracker().evaluate(withLog([g]), T1)), g.level).toEqual([]);
    };
    quiet(group(PUBLIC_LINE, { level: "warning" }));
    quiet(group("This console is public by configuration", { level: "info" }));
  });

  it("log rules have no data without a log read, and stay clear when the log lacks their templates", () => {
    expect(new AlertTracker().evaluate(snap({ at: T1 }), T1)).toEqual([]);
    expect(new AlertTracker().evaluate(snap({ at: T1, messages: null }), T1)).toEqual([]);
    expect(new AlertTracker().evaluate(withLog([group("Fetch of URL failed")]), T1)).toEqual([]);
  });

  it("a failed log read keeps a firing log finding and its acknowledgement; a clean log clears both", () => {
    const t = new AlertTracker();
    t.evaluate(withLog([group(ACL)]), T1);
    t.acknowledge("admin-exposed");
    t.evaluate(snap({ at: T1 + 5000, messages: null }), T1 + 5000);
    expect(t.visible()).toEqual([]);
    expect(ids(t.acknowledged())).toEqual(["admin-exposed"]);
    t.evaluate(withLog([]), T1 + 10_000);
    expect(t.acknowledged()).toEqual([]);
    expect(ids(t.evaluate(withLog([group(ACL)]), T1 + 15_000))).toEqual(["admin-exposed"]);
  });

  it("volume-not-opened: a recent cache-generation refusal is an error, ranks first, and its fix names the packages", () => {
    for (const level of ["warning", "error"] as const) {
      const out = new AlertTracker().evaluate(withLog([group(ACL), group(VOLUME, { level, recent: 1 })]), T1);
      // The refusal is this finding's evidence: it is not counted again under "Warnings in the log".
      expect(ids(out), level).toEqual(["volume-not-opened", "admin-exposed"]);
      expect(out[0].severity).toBe("error");
      // A written sentence; the module's own line waits in the details.
      expect(out[0].message).toBe(
        "The web server is not using the optimizer's cache: the module logged that the module and optimizer " +
          "packages use different cache layouts, so it opened nothing.",
      );
      expect(out[0].message).not.toContain("in-place optimization is OFF");
      expect(out[0].details).toEqual([VOLUME]);
      // The fix answers the cause the sentence names: the packages, not a path.
      expect(out[0].fix).toBe(
        "Install module and optimizer packages from the same release, then restart the web server and the optimizer.",
      );
      expect(out[0].fix).not.toContain("DaemonVolumePath");
      // So the path to paste is not offered either.
      expect(out[0].snippets).toBeUndefined();
      expect(out[0].doc).toBe("https://modpagespeed.com/docs/troubleshooting/#how-to-get-more-diagnostic-information");
    }
  });

  it("volume-not-opened: a cache the optimizer has left is named as such, and its fix is the path", () => {
    const moved =
      "in-place optimization is OFF: the optimizer worker's cache has moved and " +
      "/var/cache/pagespeed-optimizer/vN/cache is no longer used. Set DaemonVolumePath to " +
      "/var/cache/pagespeed-optimizer/vN/cache and restart the web server.";
    // An upgrade while the web server runs logs the different layouts first.
    const earlier = group(VOLUME, { level: "error", recent: 1, lastMs: T1 - 120_000 });
    for (const groups of [
      [group(moved, { level: "error", recent: 1 })],
      [earlier, group(moved, { level: "error", recent: 1 })],
    ]) {
      const out = new AlertTracker().evaluate(withLog(groups), T1);
      expect(ids(out)).toEqual(["volume-not-opened"]);
      expect(out[0].message).toBe(
        "The web server is not using the optimizer's cache: the optimizer moved to a new cache directory, and " +
          "DaemonVolumePath still names the old one.",
      );
      expect(out[0].details).toEqual([moved]);
      expect(out[0].fix).toContain("DaemonVolumePath");
      expect(out[0].snippets?.apache).toContain("/v4/cache");
    }
  });

  it("volume-not-opened: the start-up race, other refusals, an info line and an old refusal are not a trigger", () => {
    const notPublished =
      "in-place optimization is OFF: the optimizer worker has not published the size of its cache volume at " +
      "/var/cache/pagespeed-optimizer/vN (it may not be running yet). This module will not open that volume without " +
      "knowing the size the worker uses.";
    for (const g of [
      group(OPEN_FAILED, { level: "warning", recent: 1 }), // attempt 1 of 5: may heal on the next attempt
      group(OPEN_FAILED, { level: "error", recent: 1 }),
      group(notPublished, { level: "error", recent: 1 }),
      group(VOLUME, { level: "info", recent: 1 }),
      group(VOLUME, { level: "error", recent: 0, count: 3 }), // logged at start-up, more than 15 minutes ago
    ]) {
      const out = ids(new AlertTracker().evaluate(withLog([g]), T1));
      expect(out, `${g.level} recent=${g.recent} ${g.template.slice(0, 40)}`).not.toContain("volume-not-opened");
    }
  });

  it("volume-not-opened: the log half clears once the refusal is no longer recent", () => {
    const t = new AlertTracker();
    expect(ids(t.evaluate(withLog([group(VOLUME, { level: "warning", recent: 1 })]), T1))).toContain("volume-not-opened");
    const later = T1 + RATE_ALERT_HOLD_MS;
    expect(ids(t.evaluate(withLog([group(VOLUME, { level: "warning", recent: 0 })], { at: later }), later))).not.toContain(
      "volume-not-opened",
    );
  });

  it("a truncated log that lacks a template is no data, not a clear: the acknowledgement stays", () => {
    const t = new AlertTracker();
    t.evaluate(withLog([group(ACL)]), T1);
    t.acknowledge("admin-exposed");
    const truncated = snap({ at: T1 + 5000, messages: { groups: [group("other")], source: "module", truncated: true } });
    t.evaluate(truncated, T1 + 5000);
    expect(ids(t.acknowledged())).toEqual(["admin-exposed"]);
    t.evaluate(withLog([group("other")], { at: T1 + 10_000 }), T1 + 10_000);
    expect(t.acknowledged()).toEqual([]);
  });

  const GONE = 'Logs names, at level info, the old optimized URLs whose original is gone ("serving 404"): those need nothing.';
  const ANSWERED =
    'Logs names error answers only for optimized URLs ("origin answered 403", or "cannot access the original" after a 5xx). After a 401, 403 or 429, let the origin accept this web server\'s own requests; after a 404, check the pages\' links to files that are gone; after a 5xx, check the origin.';
  const OTHER_ANSWERED = ANSWERED.replace("names error", "names other error");

  it("fetch-failure-share: a finding with its base past 10 failures and a fifth of all fetches, none below", () => {
    const at = T1;
    const module = (failed: number, ok: number) => ({ process_start_ms: at - 3_600_000, curl_fetch_ultimate_failure: failed, curl_fetch_ultimate_success: ok });
    const many = new AlertTracker().evaluate(snap({ at, module: module(28, 17) }), at);
    const finding = many.find((a) => a.id === "fetch-failure-share");
    expect(finding?.severity).toBe("warning");
    expect(finding?.message).toBe(
      "Fetches that failed or returned an error since the web server started or reloaded: 28 of 45 (62%). Each is a failed connection, a timeout, or an error status such as 404. Those resources are served as they are. A file that keeps failing is counted each time it is tried.",
    );
    // Without the transport count the fix does not claim Logs names every one.
    expect(finding?.fix).toBe(
      `Logs names the URLs that could not be fetched at all. ${GONE} Pages that link to files that are gone, or an origin this web server cannot reach, are the usual causes.`,
    );
    // With curl_fetch_failure_count the share is split, and the fix says which part Logs names.
    const split = new AlertTracker()
      .evaluate(snap({ at, module: { ...module(28, 17), curl_fetch_failure_count: 11 } }), at)
      .find((a) => a.id === "fetch-failure-share");
    expect(split?.message).toBe(
      "Fetches that failed or returned an error since the web server started or reloaded: 28 of 45 (62%). 11 could not connect or timed out, 17 were answered with an error status such as 404. Those resources are served as they are. A file that keeps failing is counted each time it is tried.",
    );
    expect(split?.fix).toBe(
      `Logs names the URLs that could not connect or timed out: let the web server reach the origin. ${GONE} ${OTHER_ANSWERED}`,
    );
    const statusOnly = new AlertTracker()
      .evaluate(snap({ at, module: { ...module(28, 17), curl_fetch_failure_count: 0 } }), at)
      .find((a) => a.id === "fetch-failure-share");
    expect(statusOnly?.fix).toBe(`${GONE} ${OTHER_ANSWERED}`);
    // Nothing about it is a warning in the log: the link opens the lines that name those URLs.
    expect(statusOnly?.link).toBe("#/logs?source=module&level=info&q=serving%20404");
    expect(split?.link).toBe("#/logs?source=module&level=warning");
    const noAnswerOnly = new AlertTracker()
      .evaluate(snap({ at, module: { ...module(28, 17), curl_fetch_failure_count: 28 } }), at)
      .find((a) => a.id === "fetch-failure-share");
    expect(noAnswerOnly?.fix).toBe("Logs names the URLs that could not connect or timed out: let the web server reach the origin.");
    // Below either threshold: nothing.
    expect(ids(new AlertTracker().evaluate(snap({ at, module: module(9, 1) }), at))).not.toContain("fetch-failure-share");
    expect(ids(new AlertTracker().evaluate(snap({ at, module: module(30, 1000) }), at))).not.toContain("fetch-failure-share");
    // While the web server warms up, or without the counters, no verdict.
    expect(ids(new AlertTracker().evaluate(snap({ at, module: { ...module(28, 17), process_start_ms: at - 1000 } }), at))).not.toContain("fetch-failure-share");
  });

  it("fetch-failure-share: fetches for an old optimized URL whose original is gone are no failure to act on", () => {
    const at = T1;
    const module = (failed: number, gone: number, noAnswer = 0) => ({
      process_start_ms: at - 3_600_000,
      curl_fetch_ultimate_failure: failed,
      curl_fetch_ultimate_success: 52,
      curl_fetch_failure_count: noAnswer,
      num_resource_fetches_original_gone: gone,
    });
    const finding = (vars: Record<string, number>) =>
      new AlertTracker().evaluate(snap({ at, module: vars }), at).find((a) => a.id === "fetch-failure-share");
    // 34 failures of 86, 26 of them for gone originals: 8 of 60 are left, under the threshold.
    expect(finding(module(34, 26))).toBeUndefined();
    // Enough others: the finding counts those alone and says how many it left out.
    const rest = finding(module(60, 30, 4));
    expect(rest?.message).toContain("30 of 82 (37%). 4 could not connect or timed out, 26 were answered with an error status");
    expect(rest?.message).toMatch(/ Not counted here: 30 for an old optimized URL whose original is gone; those need nothing\.$/);
    // Counted apart, so the log's "serving 404" lines are not about these failures.
    expect(finding(module(30, 0))?.message).not.toContain("Not counted here");
  });

  it("fetch-failure-share: with every fetch answered, the text and the link agree on what the log holds", () => {
    const at = T1;
    const vars = {
      process_start_ms: at - 3_600_000,
      curl_fetch_ultimate_failure: 40,
      curl_fetch_ultimate_success: 10,
      curl_fetch_failure_count: 0,
      num_resource_fetches_original_gone: 0,
    };
    const finding = (groups: MessageGroup[] | null, truncated = false, over: Record<string, number> = {}) =>
      new AlertTracker()
        .evaluate(snap({ at, module: { ...vars, ...over }, messages: groups === null ? null : { groups, source: "module", truncated } }), at)
        .find((a) => a.id === "fetch-failure-share");
    const refused = group("origin answered N for the original of URL (URL)", { recent: 4 });
    const HREF = "#/logs?source=module&level=warning&q=origin%20answered";
    // The log has such lines: the link opens them.
    expect(finding([refused])?.fix).toBe(ANSWERED);
    expect(finding([refused])?.link).toBe(HREF);
    // It has none, so the failures are of the kind it does not name: no link that opens an empty list.
    expect(finding([group("Failed to open cache volume")])?.fix).toBe(ANSWERED);
    expect(finding([group("Failed to open cache volume")])?.link).toBeUndefined();
    // Not known: the log was not read, or not all of it.
    const WARNINGS = "#/logs?source=module&level=warning";
    expect(finding(null)?.link).toBe(WARNINGS);
    expect(finding([], true)?.link).toBe(WARNINGS);
    expect(finding([refused], true)?.link).toBe(HREF);
    // An origin that answers 5xx is logged in other words, after the file's name: the warnings hold it, beside any 403.
    const unavailable = group("a.css.pagespeed.cf.x.css:N: Resource based on URL but cannot access the original", { recent: 4 });
    expect(finding([unavailable])?.fix).toBe(ANSWERED);
    expect(finding([unavailable])?.link).toBe(WARNINGS);
    expect(finding([refused, unavailable])?.link).toBe(WARNINGS);
    // Also from a module that does not count the gone originals apart.
    const { num_resource_fetches_original_gone: _, ...older } = vars;
    const old = new AlertTracker()
      .evaluate(snap({ at, module: older, messages: { groups: [unavailable], source: "module", truncated: false } }), at)
      .find((a) => a.id === "fetch-failure-share");
    expect(old?.link).toBe(WARNINGS);
    // Some got no answer: those are in the log's warnings.
    expect(finding([], false, { curl_fetch_failure_count: 5 })?.link).toBe("#/logs?source=module&level=warning");
  });

  it("recent-warnings on a per-host console: a kind that is certainly another host's is left out of the count", () => {
    const unsigned = group("rule pack loaded unsigned: demo-pack@N.N.N sha256=N path=/etc/pagespeed/packs/other.json", { recent: 3 });
    const logOf = (host: string) => group(`Error opening file for append: /var/log/pagespeed/stats_log_${host}: permission denied`, { recent: 2 });
    const on = (groups: MessageGroup[], over: Partial<AlertSnapshot>) =>
      new AlertTracker().evaluate(withLog(groups, { scopeHost: "www.example.test:80", ...over }), T1).find((a) => a.id === "recent-warnings");
    // This host loads no rule pack: nothing here is about it.
    expect(on([unsigned], { hostLoadsRulePack: false })).toBeUndefined();
    // It loads one, or its configuration has not answered: counted.
    expect(on([unsigned], { hostLoadsRulePack: true })?.count).toBe(3);
    expect(on([unsigned], {})?.count).toBe(3);
    // Another host's statistics log is not this host's; its own is.
    expect(on([logOf("www.example.test:N")], {})?.count).toBe(2);
    expect(on([logOf("other.example.test:N")], {})).toBeUndefined();
    // On Windows the port follows an underscore.
    expect(on([logOf("www.example.test_N")], {})?.count).toBe(2);
    expect(on([logOf("other.example.test_N")], {})).toBeUndefined();
    // Only the port is cut, not the end of a host name that looks like one.
    for (const port of [":N", "_N"]) {
      expect(on([logOf(`shop_N${port}`)], { scopeHost: "shop_2:80" })?.count).toBe(2);
      expect(on([logOf(`shop_N${port}`)], { scopeHost: "shop:80" })).toBeUndefined();
      expect(on([logOf(`shop${port}`)], { scopeHost: "shop_2:80" })).toBeUndefined();
    }
    // The whole server's own log is no other host's: a host's console may draw its graphs from it.
    expect(on([logOf("global")], {})?.message).toBe("2 warnings in the whole server's log in the last 15 minutes, of 1 kind.");
    // What is left out is said beside what is counted.
    expect(on([unsigned, group("Fetch timed out: URL", { recent: 5 })], { hostLoadsRulePack: false })?.message).toBe(
      "5 warnings in the whole server's log in the last 15 minutes, of 1 kind, besides those about another host.",
    );
    // The whole-server console counts them all.
    expect(on([unsigned], { scopeHost: null, hostLoadsRulePack: false })?.count).toBe(3);
  });

  it("recent-warnings on a per-host console: every kind counted, said to be the whole server's log", () => {
    // The kinds as the module groups them: URLs become "URL" and digit runs "N".
    const timeout = messageTemplate("Fetch timed out: https://www.example.test/a.css");
    const failed = messageTemplate("Fetch failed (Couldn't connect to server): https://site2.example.test/b.css");
    const unsigned = messageTemplate(
      "rule pack loaded unsigned: demo-pack@1.0.0 sha256=0f3c path=/etc/pagespeed/packs/other.test.json",
    );
    // Pinned: a fixture never holds a host inside a URL the module would have replaced.
    expect(timeout).toBe("Fetch timed out: URL");
    expect(failed).toBe("Fetch failed (Couldn't connect to server): URL");
    const groups = [
      group(timeout, { recent: 12 }),
      group(failed, { level: "error", recent: 40 }),
      group(unsigned, { recent: 1 }),
      group("Failed to open cache volume", { level: "error", recent: 3 }),
    ];
    const whole = new AlertTracker().evaluate(withLog(groups), T1);
    expect(whole[0].count).toBe(56);
    expect(whole[0].message).toBe("56 warnings and errors in the last 15 minutes, of 4 kinds.");
    expect(whole[0].countWindow).toBe("in the last 15 min");
    // A per-host console counts the same kinds and says whose log it is.
    const host = new AlertTracker().evaluate(withLog(groups, { scopeHost: "www.example.test:80" }), T1);
    expect(ids(host)).toEqual(["recent-warnings"]);
    expect(host[0].count).toBe(56);
    expect(host[0].message).toBe("56 warnings and errors in the whole server's log in the last 15 minutes, of 4 kinds.");
    expect(host[0].countWindow).toBe("in the server's log in the last 15 min");
    expect(healthSummary(host, true).text).toBe(
      "Nothing needs action · 1 note · 56 warnings and errors in the server's log in the last 15 min",
    );
    // A log younger than the window: its start is said once, with whose log it is.
    const young = new AlertTracker().evaluate(snap({ at: T1, scopeHost: "www.example.test:80", messages: { groups, source: "module", truncated: false, firstMs: T1 - 5 * 60_000 } }), T1);
    expect(young[0].message).toMatch(/^56 warnings and errors in the whole server's log kept since \d\d:\d\d, of 4 kinds\.$/);
    expect(young[0].countWindow).toMatch(/^in the server's log kept since \d\d:\d\d$/);
  });

  it("recent-warnings: one info finding with the count, the kinds and the three most frequent", () => {
    const out = new AlertTracker().evaluate(
      withLog([
        group("Slow origin response for URL", { recent: 12, count: 30 }),
        group("Fetch of URL failed", { level: "error", recent: 2, count: 3 }),
        group("CycloneCache enabled at /var/cache/mod_pagespeed/", { level: "info", recent: 1 }),
        group("old warning", { recent: 0, count: 9 }),
        group("x", { recent: 1 }),
        group("y", { recent: 1 }),
      ]),
      T1,
    );
    expect(ids(out)).toEqual(["recent-warnings"]);
    expect(out[0].severity).toBe("info");
    expect(out[0].message).toBe("16 warnings and errors in the last 15 minutes, of 4 kinds.");
    expect(out[0].count).toBe(16);
    expect(out[0].countNoun).toEqual({ one: "warning or error", many: "warnings and errors" });
    expect(out[0].details).toEqual(["×12 Slow origin response for URL", "×2 Fetch of URL failed", "×1 x"]);
    expect(out[0].link).toBe("#/logs?source=module&level=warning");
    const one = new AlertTracker().evaluate(withLog([group("slow N", { recent: 1 })]), T1);
    // Only warnings counted: the finding says "warning", as the summary line does.
    expect(one[0].message).toBe("1 warning in the last 15 minutes, of 1 kind.");
    expect(one[0].countNoun).toEqual({ one: "warning", many: "warnings" });
    const three = new AlertTracker().evaluate(withLog([group("slow N", { recent: 2 }), group("x", { recent: 1 })]), T1);
    expect(three[0].message).toBe("3 warnings in the last 15 minutes, of 2 kinds.");
    const oneError = new AlertTracker().evaluate(withLog([group("Fetch of URL failed", { level: "error", recent: 1 })]), T1);
    expect(oneError[0].message).toBe("1 warning or error in the last 15 minutes, of 1 kind.");
  });

  it("one cause is one finding: a log line with a finding of its own is left out of the warnings", () => {
    // The admin warning and the cache refusal, both recent, next to an ordinary warning.
    const out = new AlertTracker().evaluate(
      withLog([
        group(ACL, { recent: 4, count: 9 }),
        group(VOLUME, { level: "error", recent: 2 }),
        group("Slow origin response for URL", { recent: 3 }),
      ]),
      T1,
    );
    expect(ids(out)).toEqual(["volume-not-opened", "admin-exposed", "recent-warnings"]);
    const recent = out[2];
    expect(recent.count).toBe(3);
    expect(recent.details).toEqual(["×3 Slow origin response for URL"]);
    // The log holds more warnings than this finding counts, and it says so.
    expect(recent.message).toBe("3 warnings in the last 15 minutes, of 1 kind, besides those with a finding of their own.");
    for (const a of out) {
      if (a.id !== "admin-exposed") expect(a.details.join("\n"), a.id).not.toContain("admin handler");
      if (a.id !== "volume-not-opened") expect(a.details.join("\n"), a.id).not.toContain("in-place optimization is OFF");
    }
    expect(healthSummary(out, true).text).toBe("2 findings need action · 1 note · 3 warnings in the last 15 min");
  });

  it("one cause is one finding: with nothing else in the log there is no warnings finding at all", () => {
    const out = new AlertTracker().evaluate(withLog([group(ACL, { recent: 4 }), group(VOLUME, { recent: 1 })]), T1);
    expect(ids(out)).toEqual(["volume-not-opened", "admin-exposed"]);
    expect(healthSummary(out, true).text).toBe("2 findings need action");
  });

  it("the admin warning stays an ordinary warning on a console that is public by configuration", () => {
    const out = new AlertTracker().evaluate(withLog([group(PUBLIC_LINE, { level: "info" }), group(ACL, { recent: 2 })]), T1);
    expect(ids(out)).toEqual(["admin-public", "recent-warnings"]);
    expect(out[1].count).toBe(2);
    expect(out[1].message).toBe("2 warnings in the last 15 minutes, of 1 kind.");
  });

  it("a slow read of any file, the statistics log included, is a warning like any other", () => {
    // The module no longer times the console's history read, so a slow read it logs is the server's own.
    const statsLog = "Slow read operation on file /var/log/pagespeed/stats_log_global: N.Nms; configure SlowFileLatencyUs to change threshold";
    const out = new AlertTracker().evaluate(withLog([group(statsLog, { recent: 2 })]), T1);
    expect(ids(out)).toEqual(["recent-warnings"]);
    expect(out[0].count).toBe(2);
  });

  it("recent-warnings: details carry template text verbatim (rendered as text by the page)", () => {
    const out = new AlertTracker().evaluate(withLog([group("<img src=x onerror=alert(N)>", { recent: 1 })]), T1);
    expect(out[0].details).toEqual(["×1 <img src=x onerror=alert(N)>"]);
  });

  it("recent-warnings: a kind whose message is empty shows the shared empty-message text", () => {
    const out = new AlertTracker().evaluate(withLog([group("", { recent: 2 }), group("   ", { recent: 1 })]), T1);
    expect(out[0].details).toEqual([`×2 ${EMPTY_MESSAGE_TEXT}`, `×1 ${EMPTY_MESSAGE_TEXT}`]);
  });
});

describe("findings from the optimizer's time base and the build", () => {
  const started = (agoMs: number): AlertSnapshot =>
    snap({ at: T1, daemonStats: { ...(snap().daemonStats as DaemonStatsResponse), started_at_ms: T1 - agoMs } });

  it("optimizer-restarted: started less than 15 minutes ago", () => {
    const out = new AlertTracker().evaluate(started(5 * 60_000), T1);
    expect(ids(out)).toEqual(["optimizer-restarted"]);
    expect(out[0].severity).toBe("info");
    expect(out[0].message).toBe("The optimizer started 5 min ago; its statistics cover only the time since then.");
    // Its serve counters survived the restart: only its own work's counts are young.
    const kept = started(5 * 60_000);
    (kept.daemonStats as DaemonStatsResponse).counters_since_ms = T1 - 8 * 86_400_000;
    expect(new AlertTracker().evaluate(kept, T1)[0].message).toBe(
      "The optimizer started 5 min ago; the counts of its own work cover only the time since then.",
    );
    // An unusable time is no start: the note agrees with the labels (serveClock).
    (kept.daemonStats as DaemonStatsResponse).counters_since_ms = 0;
    expect(new AlertTracker().evaluate(kept, T1)[0].message).toBe(
      "The optimizer started 5 min ago; its statistics cover only the time since then.",
    );
    expect(new AlertTracker().evaluate(started(30_000), T1)[0].message).toBe(
      "The optimizer started less than a minute ago; its statistics cover only the time since then.",
    );
    expect(new AlertTracker().evaluate(started(WARMUP_MS), T1)).toEqual([]);
  });

  it("optimizer-restarted: an optimizer without started_at_ms is timed by its health uptime", () => {
    const byUptime = snap({ at: T1, health: { ...(snap().health as DaemonHealthResponse), uptime_seconds: 120 } });
    expect(new AlertTracker().evaluate(byUptime, T1)[0].message).toBe(
      "The optimizer started 2 min ago; its statistics cover only the time since then.",
    );
  });

  it("optimizer-restarted: a start up to 5 minutes ahead of this clock is skew, a just-started optimizer", () => {
    expect(new AlertTracker().evaluate(started(-4 * 60_000), T1)[0].message).toBe(
      "The optimizer started less than a minute ago; its statistics cover only the time since then.",
    );
    expect(ids(new AlertTracker().evaluate(started(-5 * 60_000), T1))).toEqual(["optimizer-restarted"]);
    expect(new AlertTracker().evaluate(started(-5 * 60_000 - 1), T1)).toEqual([]);
  });

  it("optimizer-restarted: no start time, a start far in the future, or no optimizer is no finding", () => {
    expect(new AlertTracker().evaluate(snap({ at: T1 }), T1)).toEqual([]);
    expect(new AlertTracker().evaluate(started(-10 * 60_000), T1)).toEqual([]);
    expect(ids(new AlertTracker().evaluate({ ...absent("unreachable"), at: T1 }, T1))).toEqual(["daemon-unreachable"]);
  });

  it("daemon-recovered: an outage, the first load included, is remembered for 15 minutes once the optimizer answers", () => {
    const t = new AlertTracker();
    expect(ids(t.evaluate({ ...absent("unreachable"), at: T1, daemonDownAt: T1 }, T1))).toEqual(["daemon-unreachable"]);
    const back = t.evaluate(snap({ at: T1 + 5000, daemonDownAt: T1 }), T1 + 5000);
    expect(ids(back)).toEqual(["daemon-recovered"]);
    expect(back[0].severity).toBe("info");
    expect(back[0].message).toBe(`The optimizer did not answer at ${formatClock(T1)}; it is answering again.`);
    expect(t.evaluate(snap({ at: T1 + WARMUP_MS, daemonDownAt: T1 }), T1 + WARMUP_MS)).toEqual([]);
    expect(new AlertTracker().evaluate(snap({ at: T1, daemonDownAt: null }), T1)).toEqual([]);
  });

  it("dirty-build: a build stamp with uncommitted changes is an info finding", () => {
    const out = new AlertTracker().evaluate(snap({ buildStamp: "v1.16.0-86-g0cdb738df-dirty" }), T0);
    expect(ids(out)).toEqual(["dirty-build"]);
    expect(out[0].severity).toBe("info");
    expect(out[0].message).toContain("(v1.16.0-86-g0cdb738df-dirty)");
    expect(out[0].link).toBe("#/about");
    expect(new AlertTracker().evaluate(snap({ buildStamp: "v1.16.0" }), T0)).toEqual([]);
    expect(new AlertTracker().evaluate(snap({ buildStamp: "dev" }), T0)).toEqual([]);
  });
});

describe("volume-not-opened from what the web server's processes report", () => {
  const SINCE = T1 - 10 * 60_000;
  /** The five gauges; by default one process fails since SINCE and another has the cache open. */
  const gauges = (over: Record<string, number> = {}): Record<string, number> => ({
    num_resource_fetch_failures: 0,
    optimizer_volume_attached_ms: T1,
    optimizer_volume_failed_ms: T1 - 30_000,
    optimizer_volume_failing_since_ms: SINCE,
    optimizer_volume_reason: VOLUME_PROBLEM.missing,
    optimizer_volume_gave_up_ms: 0,
    ...over,
  });
  const report = (module: Record<string, number>, over: Partial<AlertSnapshot> = {}) =>
    new AlertTracker().evaluate(snap({ at: T1, module, ...over }), T1).filter((a) => a.id === "volume-not-opened");

  it("one failing process is a finding, also while others have the cache open", () => {
    const [finding] = report(gauges());
    expect(finding.message).toBe(
      `At least one web server process has not been able to use the optimizer's cache since ${formatLocalDateTime(SINCE)}: ` +
        "there is no cache of the size the optimizer uses now. Pages are served normally, but the CSS, JavaScript and " +
        "images that such a process serves are not optimized.",
    );
    expect(finding.fix).toContain("Restart the optimizer");
    expect(finding.fix).not.toContain("stopped trying");
  });

  it("stays silent without the optimizer, with an older module, and within the grace", () => {
    const none = { attached: 0, failed: 0, failing_since: 0, gave_up: 0 };
    expect(
      report(gauges(Object.fromEntries(Object.keys(none).map((k) => [`optimizer_volume_${k}_ms`, 0])))),
    ).toEqual([]);
    expect(report({ num_resource_fetch_failures: 0 })).toEqual([]);
    const failed = T1 - 30_000;
    expect(report(gauges({ optimizer_volume_failing_since_ms: failed - VOLUME_GRACE_MS + 1 }))).toEqual([]);
    expect(report(gauges({ optimizer_volume_failing_since_ms: failed - VOLUME_GRACE_MS }))).toHaveLength(1);
    // Every process recovered.
    expect(report(gauges({ optimizer_volume_failing_since_ms: 0 }))).toEqual([]);
  });

  it("a process that ended leaves no finding, given up or not", () => {
    const over = { optimizer_volume_failed_ms: T1 - VOLUME_STALE_MS };
    expect(report(gauges(over))).toEqual([]);
    expect(report(gauges({ ...over, optimizer_volume_gave_up_ms: T1 - VOLUME_STALE_MS }))).toEqual([]);
  });

  it("giving up shows at once and asks for a restart; an old one does not", () => {
    const early = { optimizer_volume_failing_since_ms: T1 - 31_000 };
    const [finding] = report(gauges({ ...early, optimizer_volume_gave_up_ms: T1 - 30_000 }));
    expect(finding.fix).toContain("Then restart the web server: a process has stopped trying.");
    expect(report(gauges({ ...early, optimizer_volume_gave_up_ms: T1 - 30_000 - VOLUME_STALE_MS }))).toEqual([]);
  });

  it("has a sentence and a fix for every reason, and for one it does not know", () => {
    const rule = ALERT_RULES.find((r) => r.id === "volume-not-opened")!;
    const texts = [...Object.values(VOLUME_PROBLEM), 99].map((reason) => {
      const [finding] = report(gauges({ optimizer_volume_reason: reason, optimizer_volume_gave_up_ms: T1 }));
      expect(finding.message).toContain("Pages are served normally");
      expect(finding.message).not.toMatch(/undefined|NaN/);
      expect(finding.fix.length).toBeGreaterThan(20);
      expect(finding.fix.match(/restart the web server/gi) ?? [], finding.fix).toHaveLength(finding.fix === rule.fix ? 0 : 1);
      return finding.message;
    });
    expect(new Set(texts).size).toBe(texts.length);
    // Permissions are the advice only where they are the cause.
    const fixOf = (reason: number) => report(gauges({ optimizer_volume_reason: reason }))[0].fix;
    expect(fixOf(VOLUME_PROBLEM.noPermission)).toContain("pagespeed group");
    expect(fixOf(VOLUME_PROBLEM.cannotOpen)).toMatch(/module log.*same release/);
    expect(fixOf(VOLUME_PROBLEM.cannotOpen)).not.toContain("group");
    expect(fixOf(VOLUME_PROBLEM.openToOthers)).toMatch(/^Restart the optimizer/);
    // Only a moved cache is a matter of the path the snippet sets.
    expect(report(gauges({ optimizer_volume_reason: VOLUME_PROBLEM.moved }))[0].fix).toBe(rule.fix);
  });

  it("the log's own lines, which name the directory, are its details and not warnings of their own", () => {
    const group = (template: string, lastMs: number): MessageGroup => ({ level: "warning", template, count: 1, recent: 1, lastMs });
    const line = "in-place optimization waits for the optimizer worker's cache volume at /srv/b/cache: no volume file";
    const messages = { groups: [group(line, T1 - 60_000)], source: "module" as const, truncated: false };
    const all = new AlertTracker().evaluate(snap({ at: T1, module: gauges(), messages }), T1);
    expect(ids(all)).toEqual(["volume-not-opened"]);
    expect(all[0].details).toEqual([line]);
    // Without the finding, the line is a warning like any other.
    const none = new AlertTracker().evaluate(snap({ at: T1, messages }), T1);
    expect(ids(none)).toEqual(["recent-warnings"]);
  });

  it("both findings show, unless the module says too that the optimizer does not answer", () => {
    const { missing, notAnswering } = VOLUME_PROBLEM;
    const found = (over: Partial<AlertSnapshot>, reason: number): string[] =>
      ids(new AlertTracker().evaluate(snap({ at: T1, module: gauges({ optimizer_volume_reason: reason }), ...over }), T1))
        .filter((id) => id === "volume-not-opened" || id === "daemon-unreachable")
        .sort();
    const down = { daemon: "unreachable", health: null, daemonStats: null } as const;
    expect(found({}, missing)).toEqual(["volume-not-opened"]);
    expect(found({}, notAnswering)).toEqual(["volume-not-opened"]);
    expect(found(down, missing)).toEqual(["daemon-unreachable", "volume-not-opened"]);
    expect(found(down, notAnswering)).toEqual(["daemon-unreachable"]);
  });
});

describe("volume-not-opened from the counters", () => {
  const vars = (served: number, css: number, js: number, image: number): Record<string, number> => ({
    num_resource_fetch_failures: 0,
    ipro_daemon_served: served,
    ipro_daemon_fallthrough: css + js + image + 1000,
    ipro_daemon_fallthrough_css: css,
    ipro_daemon_fallthrough_js: js,
    ipro_daemon_fallthrough_image: image,
  });
  /** How long before T1 each side started; `module: null` = a module that does not report process_start_ms. */
  interface Ages {
    optimizer?: number;
    module?: number | null;
  }
  const sample = (module: Record<string, number>, at: number, ages: Ages = {}): AlertSnapshot => {
    const moduleAgo = ages.module === undefined ? 3 * WARMUP_MS : ages.module;
    return snap({
      at,
      module: moduleAgo === null ? module : { ...module, process_start_ms: T1 - moduleAgo },
      messages: { groups: [], source: "module", truncated: false },
      daemonStats: { ...(snap().daemonStats as DaemonStatsResponse), started_at_ms: T1 - (ages.optimizer ?? 3 * WARMUP_MS) },
    });
  };
  /** Evaluate the samples in order on one tracker; the ids after the last one. */
  const run = (steps: Array<[Record<string, number>, number]>, ages: Ages = {}): string[] => {
    const t = new AlertTracker();
    let out: ActiveAlert[] = [];
    for (const [v, at] of steps) out = t.evaluate(sample(v, at, ages), at);
    return ids(out);
  };
  const W = VOLUME_WINDOW_MS;

  /** A tracker whose only rule records the earlier samples it is handed. */
  const recording = () => {
    const seen: { history: readonly unknown[] } = { history: [] };
    const probe: AlertRule = {
      id: "probe",
      label: "probe",
      severity: "info",
      kind: "state",
      check: (_cur, _prev, history) => {
        seen.history = [...history];
        return undefined;
      },
      message: () => "",
      fix: "",
    };
    return { tracker: new AlertTracker([probe]), seen };
  };

  it("keeps only the time and the counters the window reads from each earlier sample", () => {
    const { tracker, seen } = recording();
    const bigLog: MessageGroup[] = Array.from({ length: 500 }, (_, i) => group(`warning number ${"x".repeat(i)}`));
    for (let i = 0; i < 3; i++) {
      const at = T1 + i * 5_000;
      tracker.evaluate({ ...sample(vars(100 + i, 10, 10, 10), at), messages: { groups: bigLog, source: "module", truncated: false } }, at);
    }
    tracker.evaluate(sample(vars(103, 10, 10, 10), T1 + 15_000), T1 + 15_000);
    expect(seen.history).toHaveLength(3);
    for (const [i, kept] of seen.history.entries()) {
      expect(Object.keys(kept as object).sort()).toEqual(["at_ms", "counters"]);
      expect(kept).toEqual({
        at_ms: T1 + i * 5_000,
        counters: {
          ipro_daemon_served: 100 + i,
          ipro_daemon_fallthrough_css: 10,
          ipro_daemon_fallthrough_js: 10,
          ipro_daemon_fallthrough_image: 10,
        },
      });
    }
  });

  it("a counter the module does not report is left out of the kept sample, never kept as a gap", () => {
    const { tracker, seen } = recording();
    const partial = { ipro_daemon_served: 5, ipro_daemon_fallthrough_css: Number.NaN } as Record<string, number>;
    tracker.evaluate(sample(partial, T1), T1);
    tracker.evaluate(sample(partial, T1 + 5_000), T1 + 5_000);
    expect(seen.history).toEqual([{ at_ms: T1, counters: { ipro_daemon_served: 5 } }]);
  });

  it("the kept samples stay bounded: the window at a 5 s refresh, and the length cap at a fast one", () => {
    const { tracker, seen } = recording();
    for (let i = 0; i <= 2 * 181; i++) tracker.evaluate(sample(vars(i, 0, 0, 0), T1 + i * 5_000), T1 + i * 5_000);
    // The samples since the newest one at least the window old, before the current one.
    expect(seen.history.length).toBe(181);
    const fast = recording();
    const n = MAX_HISTORY + 500;
    for (let i = 0; i < n; i++) fast.tracker.evaluate(sample(vars(i, 0, 0, 0), T1 + i * 100), T1 + i * 100);
    expect(fast.seen.history.length).toBe(MAX_HISTORY);
    expect(MAX_HISTORY).toBe(1024);
  });

  it("fires when at least 50 optimizable requests fell through over the last 15 minutes with nothing served", () => {
    const t = new AlertTracker();
    t.evaluate(sample(vars(100, 10, 10, 10), T1 - W), T1 - W);
    t.evaluate(sample(vars(100, 20, 20, 15), T1 - W / 2), T1 - W / 2);
    const out = t.evaluate(sample(vars(100, 30, 30, 20), T1), T1);
    expect(ids(out)).toEqual(["volume-not-opened"]);
    expect(out[0].message).toBe(
      "The optimizer is answering, but none of the last 50 CSS, JavaScript and image requests was served from its cache in the last 15 minutes.",
    );
    // Nothing in the log names the packages: the two paths are what to check.
    expect(out[0].fix).toBe(
      "Point the web server's DaemonVolumePath at the optimizer's cache directory (--cache-dir) followed by /cache.",
    );
    // The path fix comes with the path directive to paste.
    expect(out[0].snippets?.nginx).toBe("pagespeed DaemonVolumePath /var/cache/pagespeed-optimizer/v4/cache;");
    // IIS too, in the form and at the path its install guide gives.
    expect(out[0].snippets?.iis).toBe('pagespeed DaemonVolumePath "C:\\ProgramData\\We-Amp\\PageSpeed\\optimizer\\cache"');
  });

  it("a statistics-log seed lets the first live sample judge the last 15 minutes", () => {
    const t = new AlertTracker();
    const reading = (v: Record<string, number>, at: number) => ({ at_ms: at, counters: v });
    expect(
      t.seed([reading(vars(100, 0, 0, 0), T1 - 2 * W), reading(vars(100, 10, 10, 10), T1 - W - 60_000), reading(vars(100, 20, 20, 15), T1 - W / 2)], T1),
    ).toBe(true);
    expect(ids(t.evaluate(sample(vars(100, 30, 30, 20), T1), T1))).toEqual(["volume-not-opened"]);
    // A reading that lacks one of the windowed counters is no evidence and is not kept.
    const gap = new AlertTracker();
    gap.seed([reading({ ipro_daemon_served: 100 }, T1 - W - 60_000)], T1);
    expect(ids(gap.evaluate(sample(vars(100, 30, 30, 20), T1), T1))).toEqual([]);
  });

  it("a window shorter than 15 minutes is no evidence, however many requests fell through", () => {
    expect(W).toBe(15 * 60_000);
    expect(run([[vars(100, 10, 10, 10), T1 - 5000], [vars(100, 500, 500, 500), T1]])).toEqual([]);
    expect(run([[vars(100, 10, 10, 10), T1 - W + 1000], [vars(100, 500, 500, 500), T1]])).toEqual([]);
  });

  it("only the last 15 minutes count: requests before the window do not", () => {
    expect(
      run([
        [vars(100, 0, 0, 0), T1 - 2 * W],
        [vars(100, 40, 40, 40), T1 - W],
        [vars(100, 50, 50, 49), T1],
      ]),
    ).toEqual([]);
  });

  it("stays quiet when something was served within the window, or fewer than 50 requests fell through", () => {
    expect(
      run([
        [vars(100, 10, 10, 10), T1 - W],
        [vars(101, 20, 20, 10), T1 - W / 2],
        [vars(101, 30, 30, 20), T1],
      ]),
    ).toEqual([]);
    expect(run([[vars(100, 10, 10, 10), T1 - W], [vars(100, 30, 30, 19), T1]])).toEqual([]);
  });

  it("stays quiet while either side is warming up: a fresh optimizer, or a freshly started web server", () => {
    const steps: Array<[Record<string, number>, number]> = [
      [vars(100, 10, 10, 10), T1 - W],
      [vars(100, 40, 40, 40), T1],
    ];
    expect(run(steps)).toEqual(["volume-not-opened"]);
    expect(run(steps, { optimizer: 60_000 })).toEqual(["optimizer-restarted"]);
    expect(run(steps, { module: 60_000 })).toEqual([]);
    expect(run(steps, { module: WARMUP_MS - 1 })).toEqual([]);
  });

  it("stays quiet without the module's start time or a per-class counter (an older module)", () => {
    const steps = (a: Record<string, number>, b: Record<string, number>): Array<[Record<string, number>, number]> => [
      [a, T1 - W],
      [b, T1],
    ];
    expect(run(steps(vars(100, 10, 10, 10), vars(100, 40, 40, 40)), { module: null })).toEqual([]);
    const older = (v: Record<string, number>) => {
      const { ipro_daemon_fallthrough_js: _js, ...rest } = v;
      return rest;
    };
    expect(run(steps(older(vars(100, 10, 10, 10)), older(vars(100, 40, 40, 40))))).toEqual([]);
  });

  it("a page view starts a fresh window: nothing sampled before resetBaseline counts", () => {
    const t = new AlertTracker();
    t.evaluate(sample(vars(100, 10, 10, 10), T1 - W), T1 - W);
    t.resetBaseline();
    expect(ids(t.evaluate(sample(vars(100, 40, 40, 40), T1), T1))).toEqual([]);
  });
});

describe("ranking and acknowledgement", () => {
  const a = (id: string, severity: AlertSeverity): ActiveAlert => ({
    id,
    label: id,
    severity,
    message: id,
    fix: "",
    details: [],
    since: 0,
  });

  it("ranks errors, then warnings, then info", () => {
    expect(ids(rankAlerts([a("i1", "info"), a("w1", "warning"), a("e1", "error"), a("i2", "info")]))).toEqual([
      "e1",
      "w1",
      "i1",
      "i2",
    ]);
  });

  it("an acknowledged finding leaves the list for the acknowledged group, and comes back when un-acknowledged", () => {
    const t = new AlertTracker();
    t.evaluate(errors(0, 2), T0);
    t.acknowledge("origin-misconfiguration");
    expect(t.visible()).toEqual([]);
    expect(ids(t.acknowledged())).toEqual(["origin-misconfiguration"]);
    expect(t.acknowledged()[0].fix).toContain("uncompressed responses");
    t.unacknowledge("origin-misconfiguration");
    expect(ids(t.visible())).toEqual(["origin-misconfiguration"]);
    expect(t.acknowledged()).toEqual([]);
  });

  it("a cleared finding forgets its acknowledgement, so it comes back armed", () => {
    const acks = memoryAckStore();
    const t = new AlertTracker(ALERT_RULES, RATE_ALERT_HOLD_MS, acks);
    t.evaluate(errors(0, 2), T0);
    t.acknowledge("origin-misconfiguration");
    expect(acks.has("origin-misconfiguration")).toBe(true);
    t.evaluate(errors(0, 0), T0 + 5000);
    expect(acks.has("origin-misconfiguration")).toBe(false);
    expect(ids(t.evaluate(errors(0, 2), T0 + 10_000))).toEqual(["origin-misconfiguration"]);
  });

  it("an acknowledgement survives a reload through the store", () => {
    const m = new Map<string, string>();
    const storage = {
      getItem: (k: string) => m.get(k) ?? null,
      setItem: (k: string, v: string) => void m.set(k, v),
    } as unknown as Storage;
    const first = new AlertTracker(ALERT_RULES, RATE_ALERT_HOLD_MS, createAckStore(storage));
    first.evaluate(errors(0, 2), T0);
    first.acknowledge("origin-misconfiguration");
    const second = new AlertTracker(ALERT_RULES, RATE_ALERT_HOLD_MS, createAckStore(storage));
    expect(second.evaluate(errors(0, 2), T0 + 5000)).toEqual([]);
    expect(ids(second.acknowledged())).toEqual(["origin-misconfiguration"]);
  });
});

describe("a fix that names a setting comes with the setting to paste", () => {
  // A directive (two or more capitalised words run together) or a command-line flag.
  const NAMES_SETTING = /\b(?:[A-Z][a-z]+){2,}\b|--[a-z][a-z-]+/;
  // admin-public: "Nothing to do", the setting is named as the reason, not as something to change.
  // daemon-unreachable: the directive to check; its packaged value is the built-in default, so a
  // pasted line would change nothing.
  // image-work-dropped: how far to raise the limit depends on the server; Savings shows the current value.
  const NOTHING_TO_PASTE = ["admin-public", "daemon-unreachable", "image-work-dropped"];
  const byId = (id: string) => ALERT_RULES.find((r) => r.id === id)!;

  it("every rule whose fix names a setting has snippets", () => {
    for (const rule of ALERT_RULES) {
      if (NAMES_SETTING.test(rule.fix) && !NOTHING_TO_PASTE.includes(rule.id)) {
        expect(rule.snippets, rule.id).toBeDefined();
      }
    }
    expect(ALERT_RULES.filter((r) => NAMES_SETTING.test(r.fix)).map((r) => r.id)).toEqual([
      "volume-not-opened",
      "daemon-unreachable",
      "image-work-dropped",
    ]);
    // The access rule's fix is a block per server, so its sentence names none of them.
    expect(ALERT_RULES.filter((r) => r.snippets).map((r) => r.id)).toEqual(["volume-not-opened", "admin-exposed"]);
  });

  it("each snippet names the setting in its server's own syntax, with packaged defaults only", () => {
    expect(byId("volume-not-opened").snippets).toEqual({
      apache: "ModPagespeedDaemonVolumePath /var/cache/pagespeed-optimizer/v4/cache",
      nginx: "pagespeed DaemonVolumePath /var/cache/pagespeed-optimizer/v4/cache;",
      iis: 'pagespeed DaemonVolumePath "C:\\ProgramData\\We-Amp\\PageSpeed\\optimizer\\cache"',
    });
    expect(byId("daemon-unreachable").snippets).toBeUndefined();
    expect(byId("admin-exposed").snippets).toEqual({
      apache:
        "<Location /pagespeed_admin>\n    Require local\n</Location>\n" +
        "<Location /pagespeed_global_admin>\n    Require local\n</Location>",
      nginx:
        "location = /pagespeed_admin { allow 127.0.0.1; allow ::1; deny all; }\n" +
        "location ^~ /pagespeed_admin/ { allow 127.0.0.1; allow ::1; deny all; }\n" +
        "location = /pagespeed_global_admin { allow 127.0.0.1; allow ::1; deny all; }\n" +
        "location ^~ /pagespeed_global_admin/ { allow 127.0.0.1; allow ::1; deny all; }",
      iis: "pagespeed InfoUrlsLocalOnly on",
    });
  });

  it("snippets carry no host of a real installation: only loopback addresses and packaged paths", () => {
    for (const rule of ALERT_RULES) {
      for (const text of Object.values(rule.snippets ?? {})) {
        expect(text, rule.id).not.toMatch(/https?:|\.test\b|\.com\b/);
        expect(text.replace(/127\.0\.0\.1(\/32)?/g, ""), rule.id).not.toMatch(/\d+\.\d+\.\d+\.\d+/);
      }
    }
  });

  it("a finding carries its rule's snippets", () => {
    const tracker = new AlertTracker();
    const out = tracker.evaluate(withLog([group(ACL)]), T1);
    expect(out.map((a) => a.id)).toEqual(["admin-exposed"]);
    expect(out[0].snippets).toBe(byId("admin-exposed").snippets);
    const none = new AlertTracker().evaluate(snap({ daemon: "unreachable", health: null, daemonStats: null }), T0);
    expect(none.find((a) => a.snippets)).toBeUndefined();
  });

  it("the snippets belong to the rule's own fix: a sample whose fix comes from fixFor shows none", () => {
    const rule: AlertRule = {
      id: "two-causes",
      label: "Two causes",
      severity: "warning",
      kind: "state",
      check: () => true,
      message: () => "m",
      fix: "Set SomeSetting.",
      fixFor: (cur) => (cur.daemon === "unreachable" ? "Install the other package." : undefined),
      snippets: { apache: "ModPagespeedSomeSetting on" },
    };
    const tracker = new AlertTracker([rule]);
    expect(tracker.evaluate(snap(), T0)[0].snippets).toEqual({ apache: "ModPagespeedSomeSetting on" });
    const other = tracker.evaluate(snap({ daemon: "unreachable" }), T0 + 5_000)[0];
    expect(other.fix).toBe("Install the other package.");
    expect(other.snippets).toBeUndefined();
    expect(tracker.evaluate(snap(), T0 + 10_000)[0].snippets).toEqual({ apache: "ModPagespeedSomeSetting on" });
  });
});

describe("active and earlier findings", () => {
  const dropped = (n: number, at: number): AlertSnapshot =>
    // Past the count that is worth a change (loadSkips): the finding's own threshold.
    snap({ at, module: { image_rewrites_dropped_due_to_load: 100 + n, process_start_ms: T1 - 3 * WARMUP_MS } });

  it("a rate finding is active for the hold after its last rise, then listed as earlier and not counted", () => {
    const t = new AlertTracker();
    t.evaluate(dropped(1, T1), T1);
    expect(ids(t.evaluate(dropped(2, T1 + 5_000), T1 + 5_000))).toEqual(["image-work-dropped"]);
    expect(ids(t.evaluate(dropped(2, T1 + 60_000), T1 + 60_000))).toEqual(["image-work-dropped"]);
    expect(ids(t.evaluate(dropped(2, T1 + 70_000), T1 + 70_000))).toEqual([]);
    expect(t.earlier()).toEqual([
      { id: "image-work-dropped", label: "Image work dropped under load", severity: "warning", lastSeen: T1 + 5_000 },
    ]);
    // A new rise makes it active again and takes it off the earlier list.
    expect(ids(t.evaluate(dropped(3, T1 + 75_000), T1 + 75_000))).toEqual(["image-work-dropped"]);
    expect(t.earlier()).toEqual([]);
  });

  it("off the Overview the hold is 90 s, as samples are 30 s apart", () => {
    expect(RATE_ALERT_HOLD_SLOW_MS).toBe(90_000);
    const t = new AlertTracker();
    t.evaluate(dropped(1, T1), T1, RATE_ALERT_HOLD_SLOW_MS);
    t.evaluate(dropped(2, T1 + 30_000), T1 + 30_000, RATE_ALERT_HOLD_SLOW_MS);
    expect(ids(t.evaluate(dropped(2, T1 + 90_000), T1 + 90_000, RATE_ALERT_HOLD_SLOW_MS))).toEqual(["image-work-dropped"]);
    expect(ids(t.evaluate(dropped(2, T1 + 120_000), T1 + 120_000, RATE_ALERT_HOLD_SLOW_MS))).toEqual([]);
    expect(t.earlier().map((e) => e.id)).toEqual(["image-work-dropped"]);
  });

  it("a state finding is active exactly while its state holds and is never listed as earlier", () => {
    const t = new AlertTracker();
    t.evaluate(snap({ at: T1, daemon: "unreachable", health: null, daemonStats: null }), T1);
    t.evaluate(snap({ at: T1 + 5_000 }), T1 + 5_000);
    expect(t.earlier()).toEqual([]);
  });

  it("a seeded rise within the last hour is earlier on open, from the log; an older one seeds nothing", () => {
    expect(SEED_WINDOW_MS).toBe(60 * 60_000);
    const t = new AlertTracker();
    const reading = (n: number, at: number) => ({ at_ms: at, counters: { image_rewrites_dropped_due_to_load: 100 + n } });
    expect(t.seed([reading(1, T1 - 40 * 60_000), reading(4, T1 - 30 * 60_000), reading(4, T1 - 60_000)], T1)).toBe(true);
    expect(t.earlier()).toEqual([
      { id: "image-work-dropped", label: "Image work dropped under load", severity: "warning", lastSeen: T1 - 30 * 60_000, fromLog: true },
    ]);
    // Not active: the event is over, so it does not raise the verdict.
    expect(ids(t.evaluate(dropped(4, T1), T1))).toEqual([]);
    const old = new AlertTracker();
    expect(old.seed([reading(1, T1 - 3 * 3_600_000), reading(4, T1 - 2 * 3_600_000)], T1)).toBe(false);
    expect(old.earlier()).toEqual([]);
  });

  it("only the two rules the statistics log can feed are seeded", () => {
    expect([...SEEDED_COUNTERS].sort()).toEqual(
      [
        "image_rewrites_dropped_due_to_load",
        "ipro_daemon_fallthrough_css",
        "ipro_daemon_fallthrough_image",
        "ipro_daemon_fallthrough_js",
        "ipro_daemon_served",
      ].sort(),
    );
  });
});

describe("the HTML cache breaker findings", () => {
  const view = {
    state: "content" as const,
    counter: "daemon_html_hit_forbidden_header",
    counterText: "",
    since: "2026-09-21 14:13:20 UTC",
    sinceMs: 1_790_000_000_000,
    mode: "report-only",
    generation: "3",
    unreadable: false,
    writePending: false,
    persisted: true,
    rearmable: true,
    rearmGeneration: "3",
    rearmTripTimeS: 1_790_000_000,
  };
  const rule = (id: string) => ALERT_RULES.find((r) => r.id === id)!;

  it("is up exactly while the breaker is tripped; not read is clear, a failed read is no data", () => {
    const r = rule("html-cache-tripped");
    expect(r.severity).toBe("warning");
    expect(r.kind).toBe("state");
    expect(r.degraded).toBe(true);
    expect(r.check(snap({ breaker: view }), null, [])).toBe(true);
    expect(r.check(snap({ breaker: "armed" }), null, [])).toBe(false);
    expect(r.check(snap({}), null, [])).toBe(false);
    expect(r.check(snap({ breaker: null }), null, [])).toBeUndefined();
    expect(r.message(snap({ breaker: view }), null, [])).toBe(
      `The HTML cache stopped serving stored pages for this host (tripped at 2026-09-21 14:13:20 UTC by daemon_html_hit_forbidden_header).`,
    );
    expect(r.link).toBe("#/html-cache");
    expect(r.doc).toBe("https://modpagespeed.com/docs/html-cache/#the-breaker");
  });

  it("tells a public console to re-arm from the server itself", () => {
    const r = rule("html-cache-tripped");
    expect(r.fix).toBe("Open the HTML cache report to see why. Re-arm after the cause is fixed.");
    expect(r.fixFor?.(snap({ breaker: view, publicByConfig: true }), null, [])).toBe(
      "Open the HTML cache report to see why. Re-arm from the server itself after the cause is fixed; the documentation gives the steps.",
    );
    expect(r.fixFor?.(snap({ breaker: view }), null, [])).toBeUndefined();
  });

  it("notes HTML requests that could not use serving since the console was opened", () => {
    const r = rule("html-cache-serve-unavailable");
    expect(r.severity).toBe("info");
    const at = (n: number, atOpen: number | null) => snap({ module: { daemon_html_serve_unavailable: n }, serveUnavailableAtOpen: atOpen });
    expect(r.check(at(5, 5), null, [])).toBe(false);
    expect(r.check(at(7, 5), null, [])).toBe(true);
    expect(r.check(at(7, null), null, [])).toBeUndefined();
    expect(r.message(at(7, 5), null, [])).toBe("2 HTML requests could not be answered from the HTML cache since this console was opened.");
  });
});

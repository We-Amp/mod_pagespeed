// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.

import { describe, expect, it } from "vitest";
import { ApiError } from "$lib/api/client";
import {
  graphsView,
  historyFirst,
  historyNoteText,
  intervalLabel,
  isGraphsAbsent,
  isStatisticsLogOff,
  LIVE_ONLY_SUFFIX,
  perVhostConsoleHref,
} from "./graphs-view";

describe("isStatisticsLogOff", () => {
  it("is the module's own 404 while it writes no statistics log, and no other refusal", () => {
    // What the client makes of the module's answer: the status and the body's reason.
    expect(isStatisticsLogOff(new ApiError(404, "console_logger must be enabled to use '?json' query parameter."))).toBe(true);
    expect(isGraphsAbsent(new ApiError(404, "console_logger must be enabled to use '?json' query parameter."))).toBe(true);
    expect(isStatisticsLogOff(new ApiError(404, "Unknown admin page: graphs"))).toBe(false);
    expect(isStatisticsLogOff(new ApiError(404, "Not Found"))).toBe(false);
    expect(isStatisticsLogOff(new ApiError(501, "console_logger must be enabled"))).toBe(false);
    expect(isStatisticsLogOff(new Error("console_logger must be enabled"))).toBe(false);
  });
});

describe("graphsView", () => {
  it("an error body means the server has no graphs endpoint here", () => {
    expect(graphsView({ error: "console_logger must be enabled to use '?json'" })).toEqual({
      kind: "absent",
      detail: "console_logger must be enabled to use '?json'",
    });
    expect(graphsView("<html>")).toEqual({ kind: "absent", detail: "unexpected reply" });
  });
  it("{} means the statistics log has no samples at all yet", () => {
    expect(graphsView({})).toEqual({ kind: "no-log" });
  });
  it("a log with nothing in the range is an empty range", () => {
    expect(graphsView({ timestamps: [], variables: {} })).toEqual({ kind: "empty-range" });
    expect(graphsView({ timestamps: [1, 2], variables: { a: [] } })).toEqual({ kind: "empty-range" });
  });
  it("samples become series; a non-number becomes a gap, not a dropped slot", () => {
    expect(graphsView({ timestamps: [1000, 2000, 3000], variables: { a: [1, 2, 3], b: [3, "x", null] } })).toEqual({
      kind: "data",
      timestamps: [1000, 2000, 3000],
      graphs: [{ name: "a", data: [1, 2, 3] }, { name: "b", data: [3, null, null] }],
    });
    expect(graphsView({ timestamps: [1000], graphs: [{ name: "c", data: [5] }, { data: [1] }] })).toEqual({
      kind: "data",
      timestamps: [1000],
      graphs: [{ name: "c", data: [5] }],
    });
  });

  it("a non-numeric sample in the middle of a series does not shift the samples after it", () => {
    // Without a gap in its place, the "5" at index 2 would slide to index 1
    // and read against timestamps[1] (2000) instead of its own timestamps[2]
    // (3000) -- exactly the misalignment a dropped (rather than gapped)
    // sample would cause.
    const view = graphsView({
      timestamps: [1000, 2000, 3000, 4000],
      variables: { mixed: [1, "bad", 5, 8] },
    });
    expect(view).toEqual({
      kind: "data",
      timestamps: [1000, 2000, 3000, 4000],
      graphs: [{ name: "mixed", data: [1, null, 5, 8] }],
    });
    if (view.kind === "data") {
      expect(view.graphs[0].data).toHaveLength(view.timestamps.length);
    }
  });
});

describe("isGraphsAbsent", () => {
  it("404 and 501 mean no endpoint; anything else is a failure", () => {
    expect(isGraphsAbsent(new ApiError(404, "Unknown admin page: graphs"))).toBe(true);
    expect(isGraphsAbsent(new ApiError(501, "x"))).toBe(true);
    expect(isGraphsAbsent(new ApiError(500, "x"))).toBe(false);
    expect(isGraphsAbsent(new Error("x"))).toBe(false);
  });
});

describe("intervalLabel", () => {
  it("names the typical gap between samples", () => {
    expect(intervalLabel([0, 5000, 10000, 15000])).toBe("5 s");
    expect(intervalLabel([0, 60_000, 120_000])).toBe("1 min");
    expect(intervalLabel([0, 300_000, 600_000, 660_000])).toBe("5 min");
    expect(intervalLabel([0, 7_200_000])).toBe("2 h");
  });
  it("is unknown with fewer than two distinct samples", () => {
    expect(intervalLabel([])).toBeNull();
    expect(intervalLabel([1000])).toBeNull();
    expect(intervalLabel([1000, 1000])).toBeNull();
  });
});

describe("perVhostConsoleHref", () => {
  it("points the global console at this host's own console", () => {
    expect(perVhostConsoleHref("/pagespeed_global_admin")).toBe("/pagespeed_admin/#/graphs");
  });
  it("has no answer for a renamed admin path", () => {
    expect(perVhostConsoleHref("/secret-admin")).toBeNull();
    expect(perVhostConsoleHref("")).toBeNull();
  });
  it("is null for a path that would not stay on this host", () => {
    for (const base of [
      "//other.test/pagespeed_global_admin",
      "///other.test/pagespeed_global_admin",
      "/\\other.test/pagespeed_global_admin",
      "\\\\other.test/pagespeed_global_admin",
      "javascript:x/pagespeed_global_admin",
      "https://other.test/pagespeed_global_admin",
      "pagespeed_global_admin",
    ]) {
      expect(perVhostConsoleHref(base), base).toBeNull();
    }
  });
  it("keeps a same-host path, whatever it holds after its first slash", () => {
    expect(perVhostConsoleHref("/a//b/pagespeed_global_admin")).toBe("/a//b/pagespeed_admin/#/graphs");
    expect(perVhostConsoleHref("/%2F%2Fother.test/pagespeed_global_admin")).toBe("/%2F%2Fother.test/pagespeed_admin/#/graphs");
    const here = "https://site-a.test";
    for (const base of ["/pagespeed_global_admin", "/site/pagespeed_global_admin", "/a//b/pagespeed_global_admin"]) {
      expect(new URL(perVhostConsoleHref(base)!, here).origin).toBe(here);
    }
  });
});

describe("a counter the log does not record", () => {
  it("comes back as nulls when asked by name, and reads as absent: live-only, not a line of gaps", () => {
    const v = graphsView({
      timestamps: [1000, 2000, 3000],
      variables: { num_resource_fetch_failures: [null, null, null], num_flushes: [1, null, 3] },
    });
    expect(v.kind).toBe("data");
    if (v.kind !== "data") return;
    expect(v.graphs.map((g) => g.name)).toEqual(["num_flushes"]);
    expect(v.graphs[0].data).toEqual([1, null, 3]);
  });
});

describe("historyFirst", () => {
  it("puts the counters with logged history first and keeps the order within each group", () => {
    const logged = new Set(["b", "e"]);
    expect(historyFirst(["a", "b", "c", "d", "e"], (n) => logged.has(n))).toEqual({ names: ["b", "e", "a", "c", "d"], logged: 2 });
  });
  it("leaves a list that is all one kind as it is", () => {
    expect(historyFirst(["a", "b"], () => true)).toEqual({ names: ["a", "b"], logged: 2 });
    expect(historyFirst(["a", "b"], () => false)).toEqual({ names: ["a", "b"], logged: 0 });
    expect(historyFirst([], () => true)).toEqual({ names: [], logged: 0 });
  });
});

describe("historyNoteText", () => {
  it("says how many of the counters have logged history", () => {
    expect(historyNoteText(3, 40)).toBe(
      "History is logged for 3 of these counters. The others show only the samples taken while this page is open.",
    );
  });
  it("says nothing when every counter has history, or there are none", () => {
    expect(historyNoteText(5, 5)).toBeNull();
    expect(historyNoteText(0, 0)).toBeNull();
  });
  it("does not say \"0 of\" when none has history", () => {
    expect(historyNoteText(0, 4)).toBe(
      "No history is logged for these counters. They show only the samples taken while this page is open.",
    );
  });
  it("gives the live-only tag a suffix that says what it means", () => {
    expect(`Live only${LIVE_ONLY_SUFFIX}`).toBe("Live only — no logged history; samples since this page opened");
  });
});

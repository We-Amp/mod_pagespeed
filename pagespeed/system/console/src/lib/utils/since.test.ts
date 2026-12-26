// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.

import { describe, expect, it } from "vitest";
import { agoPhrase, serveClock, sinceLabel, sinceSentence, startedWord, twoClocksNote, uptimeText, WARMUP_MS } from "./since";

const NOW = Date.parse("2026-10-02T12:00:00Z");

describe("uptimeText", () => {
  it("rounds as the other pages' ages do, so one start never reads as two ages", () => {
    // 2 d 3 h 40 min: "about 2 d 4 h" in both places, not "2 d 3 h" in one.
    const s = (2 * 24 + 3) * 3600 + 40 * 60;
    expect(uptimeText(s)).toBe("about 2 d 4 h");
    expect(agoPhrase(NOW - s * 1000, NOW)).toBe("about 2 d 4 h ago");
    expect(uptimeText(30)).toBe("under 1 min");
    expect(uptimeText(undefined)).toBe("—");
    expect(uptimeText(-1)).toBe("—");
  });
});

describe("sinceLabel", () => {
  it("labels minutes, hours and days", () => {
    expect(sinceLabel(NOW - 30_000, NOW).text).toBe("since 1 min");
    expect(sinceLabel(NOW - 5 * 60_000, NOW).text).toBe("since 5 min");
    expect(sinceLabel(NOW - 90 * 60_000, NOW).text).toBe("since 1 h");
    expect(sinceLabel(NOW - 23 * 60 * 60_000, NOW).text).toBe("since 23 h");
    expect(sinceLabel(NOW - 3 * 86_400_000, NOW).text).toBe("since 3 d");
  });

  it("carries the ISO instant for a tooltip", () => {
    const label = sinceLabel(NOW - 5 * 60_000, NOW);
    expect(label.iso).toBe(new Date(NOW - 5 * 60_000).toISOString());
  });

  it("flags windows younger than the warm-up period", () => {
    expect(sinceLabel(NOW - WARMUP_MS + 1, NOW).warming).toBe(true);
    expect(sinceLabel(NOW - WARMUP_MS, NOW).warming).toBe(false);
    expect(sinceLabel(NOW - 3 * 86_400_000, NOW).warming).toBe(false);
  });

  it("says 'since restart or reload' for absent, non-finite and future starts", () => {
    expect(sinceLabel(undefined, NOW)).toEqual({
      text: "since restart or reload",
      iso: null,
      warming: false,
    });
    expect(sinceLabel(null, NOW).text).toBe("since restart or reload");
    expect(sinceLabel(Number.NaN, NOW).text).toBe("since restart or reload");
    // A start up to five minutes ahead (clock skew between hosts) still labels.
    expect(sinceLabel(NOW + 2_000, NOW).text).toBe("since 1 min");
    expect(sinceLabel(NOW + 60_000, NOW).text).toBe("since 1 min");
    expect(sinceLabel(NOW + 5 * 60_000, NOW).text).toBe("since 1 min");
    // Further ahead than that is not a believable start.
    expect(sinceLabel(NOW + 5 * 60_000 + 1, NOW).text).toBe("since restart or reload");
    expect(sinceLabel(NOW + 6 * 60_000, NOW).text).toBe("since restart or reload");
  });

  it("treats a start of zero or below as unknown, not as the epoch", () => {
    expect(sinceLabel(0, NOW)).toEqual({
      text: "since restart or reload",
      iso: null,
      warming: false,
    });
    expect(sinceLabel(-5, NOW).text).toBe("since restart or reload");
  });
});

describe("sinceSentence", () => {
  it("is the one since sentence, to the minute", () => {
    const now = Date.UTC(2026, 11, 10, 10, 0, 0);
    expect(sinceSentence(sinceLabel(now - (6 * 60 + 50) * 60_000, now), "web server", now)).toBe(
      "Since the web server started 6 h 50 min ago",
    );
    expect(sinceSentence(sinceLabel(now - (6 * 60 + 59) * 60_000 - 20_000, now), "optimizer", now)).toBe(
      "Since the optimizer started about 7 h ago",
    );
    expect(sinceSentence(sinceLabel(now - 20_000, now), "optimizer", now)).toBe("Since the optimizer started under 1 min ago");
    expect(sinceSentence(sinceLabel(null, now), "optimizer", now)).toBe("Since the optimizer last started");
    expect(sinceSentence(null, "web server", now)).toBe("Since the web server last started");
  });
});

describe("startedWord", () => {
  const start = Date.UTC(2026, 11, 20, 8, 0, 0);
  it("tells a reload from a start where the module says so", () => {
    expect(startedWord({ server_start_ms: start, server_reload_generation: 0 })).toBe("started");
    expect(startedWord({ server_start_ms: start, server_reload_generation: 2 })).toBe("reloaded");
    // The server's own start is not known: both are possible.
    expect(startedWord({ server_start_ms: 0, server_reload_generation: 0 })).toBe("started or reloaded");
    expect(startedWord({ server_start_ms: start })).toBe("started or reloaded");
    // A module without the fields, or no answer.
    expect(startedWord({ process_start_ms: start })).toBe("started");
    expect(startedWord(null)).toBe("started");
  });
  it("is said in the page's since sentence and in the two-clocks line", () => {
    const now = start + 3 * 3_600_000;
    expect(sinceSentence(sinceLabel(start, now), "web server", now, "reloaded")).toBe("Since the web server reloaded 3 h ago");
    expect(twoClocksNote(start, { event: "optimizer", startMs: start }, now, "reloaded")).toContain("the web server reloaded 3 h ago, ");
  });
});

describe("agoPhrase", () => {
  it("is the history span's rounding, never floored to the hour", () => {
    const now = Date.UTC(2026, 11, 20, 8, 38, 50);
    expect(agoPhrase(now - (88 * 60 + 3) * 1000, now)).toBe("about 1 h 30 min ago");
    expect(agoPhrase(now - 3 * 3_600_000, now)).toBe("3 h ago");
    expect(agoPhrase(now - 20_000, now)).toBe("under 1 min ago");
    expect(agoPhrase(now + 60_000, now)).toBe("under 1 min ago");
  });
});

describe("twoClocksNote", () => {
  it("names both starts, once, and only when both are known", () => {
    const now = Date.UTC(2026, 11, 20, 8, 38, 50);
    expect(twoClocksNote(now - 88 * 60_000, { event: "optimizer", startMs: now - 101 * 60_000 }, now)).toBe(
      "The web server and the optimizer count from their own starts: the web server started about 1 h 30 min ago, " +
        "the optimizer about 1 h 40 min ago. Each card says which one it counts from.",
    );
    expect(twoClocksNote(now - 88 * 60_000, { event: "optimizer's counters", startMs: now - 8 * 86_400_000 }, now)).toBe(
      "The web server and the optimizer count from their own starts: the web server started about 1 h 30 min ago, " +
        "the optimizer's counters 8 d ago. Each card says which one it counts from.",
    );
    expect(twoClocksNote(null, { event: "optimizer", startMs: now }, now)).toBeNull();
    expect(twoClocksNote(now, { event: "optimizer", startMs: null }, now)).toBeNull();
  });
});

describe("serveClock", () => {
  const since = Date.UTC(2026, 11, 12, 6, 41);
  const started = Date.UTC(2026, 11, 20, 8, 0);

  it("goes by the counters' own start, which outlives the process", () => {
    const clock = serveClock({ counters_since_ms: since, started_at_ms: started });
    expect(clock).toEqual({ event: "optimizer's counters", startMs: since });
    const now = since + 8 * 86_400_000;
    expect(sinceSentence(sinceLabel(clock.startMs, now), clock.event, now)).toBe("Since the optimizer's counters started 8 d ago");
  });

  it("goes by the optimizer's start where an older one reports no such time, or an unusable one", () => {
    expect(serveClock({ started_at_ms: started })).toEqual({ event: "optimizer", startMs: started });
    for (const bad of [0, -1, NaN, Infinity]) {
      expect(serveClock({ counters_since_ms: bad, started_at_ms: started })).toEqual({ event: "optimizer", startMs: started });
    }
    for (const none of [null, undefined, {}, { started_at_ms: 0 }]) {
      expect(serveClock(none)).toEqual({ event: "optimizer", startMs: null });
    }
  });
});

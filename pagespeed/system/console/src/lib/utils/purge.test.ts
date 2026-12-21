// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.

import { describe, expect, it } from "vitest";
import {
  PURGE_TEXT,
  lastPurge,
  parsePurgeSet,
  perHostPurgeLine,
  purgeAllConfirm,
  purgeAllHint,
  purgeFieldHint,
  purgeReach,
  purgeResult,
  purgesEntireCache,
  wildcardConfirmText,
} from "./purge";

describe("parsePurgeSet", () => {
  it("keeps each URL's time, newest first, and the whole-cache time apart", () => {
    const raw = {
      purge_set:
        "Global@Tue, 15 Dec 2026 10:00:00 GMT\n" +
        "https://a.example/old.css@Tue, 15 Dec 2026 11:00:00 GMT\n" +
        "https://a.example/new.js@Tue, 15 Dec 2026 12:30:00 GMT\n",
    };
    const out = parsePurgeSet(raw);
    expect(out.global_invalidation_timestamp_ms).toBe(Date.UTC(2026, 11, 15, 10));
    expect(out.purged).toEqual([
      { url: "https://a.example/new.js", atMs: Date.UTC(2026, 11, 15, 12, 30) },
      { url: "https://a.example/old.css", atMs: Date.UTC(2026, 11, 15, 11) },
    ]);
    expect(out.purge_set).toEqual(["https://a.example/new.js", "https://a.example/old.css"]);
  });

  it("a URL with @ in it keeps its text; an unparsed time is listed last, without a time", () => {
    const out = parsePurgeSet({
      purge_set: "https://a.example/u@x.png@junk\nhttps://a.example/b.png@Tue, 15 Dec 2026 11:00:00 GMT",
    });
    expect(out.purged).toEqual([
      { url: "https://a.example/b.png", atMs: Date.UTC(2026, 11, 15, 11) },
      { url: "https://a.example/u@x.png", atMs: null },
    ]);
  });

  it("an empty or missing set is nothing", () => {
    expect(parsePurgeSet({})).toEqual({});
    expect(parsePurgeSet({ purge_set: "" })).toEqual({});
    expect(parsePurgeSet({ purge_set: "Global@junk" })).toEqual({});
  });

  it("the module's 1 January 1970 for the whole-cache time means never", () => {
    expect(parsePurgeSet({ purge_set: "Global@Thu, 01 Jan 1970 00:00:00 GMT" })).toEqual({});
  });
});

describe("lastPurge", () => {
  const DEC_9 = Date.UTC(2026, 11, 9, 18, 41, 53);
  const DEC_15 = Date.UTC(2026, 11, 15, 10);

  it("never, when neither the purge set nor the cache.flush file has a time", () => {
    expect(lastPurge(undefined, 0)).toEqual({ label: "Entire cache last purged:", atMs: null, how: "", known: true });
    expect(lastPurge(null, undefined)).toEqual({ label: "Entire cache last purged:", atMs: null, how: "", known: true });
    expect(lastPurge(0, "x")).toEqual({ label: "Entire cache last purged:", atMs: null, how: "", known: true });
  });

  it("not known while the statistics are unread or failed: no \"never\"", () => {
    expect(lastPurge(undefined, undefined, false).known).toBe(false);
    // A whole-cache time in the purge set is known whatever the statistics did.
    expect(lastPurge(DEC_15, undefined, false)).toMatchObject({ atMs: DEC_15, known: true });
  });

  it("a flush purge, when it is the later one, is a purge of the entire cache, made by the flush file", () => {
    expect(lastPurge(undefined, DEC_9)).toEqual({
      label: "Entire cache last purged:",
      atMs: DEC_9,
      how: " (by the flush file)",
      known: true,
    });
    expect(lastPurge(DEC_9 - 1, DEC_9).atMs).toBe(DEC_9);
  });

  it("a purge of the entire cache from the console, when it is the later one", () => {
    expect(lastPurge(DEC_15, DEC_9)).toEqual({ label: "Entire cache last purged:", atMs: DEC_15, how: "", known: true });
  });
});

describe("purge wording", () => {
  it("a trailing * purges the entire cache, whatever comes before it", () => {
    expect(purgesEntireCache("*")).toBe(true);
    expect(purgesEntireCache(" https://x.example/* ")).toBe(true);
    expect(purgesEntireCache("https://x.example/a.css")).toBe(false);
    expect(purgesEntireCache("https://x.example/*.css")).toBe(false);
  });

  it("names the text typed in the question", () => {
    expect(wildcardConfirmText(" https://x/* ")).toBe(
      '"https://x/*" ends in *, which purges the entire cache, not only matching URLs. Continue?',
    );
  });
});

describe("purge result", () => {
  const at = new Date(2026, 11, 15, 14, 2, 10).getTime();
  const url = "https://site-a.test/a.css";
  const reply = (fields: Record<string, unknown>) => ({ success: true, message: "Purge successful", rewrite: "cleared", ...fields }) as never;
  const opened = `Purged ${url} at 14:02. Rewritten copy and rewrite results: cleared.`;

  it("a URL on this cache path: both parts, each from the answer", () => {
    expect(purgeResult(url, at, reply({ optimizer_cache: "cleared", cache_path: "this" }), false)).toEqual({
      text: `${opened} Stored page and optimized files: cleared.`,
      ok: true,
    });
    expect(purgeResult(url, at, reply({ optimizer_cache: "none_stored", cache_path: "this" }), false).text).toBe(
      `${opened} Stored page and optimized files: none stored.`,
    );
  });

  it("not removed yet still says a copy from before the purge is not served, and no cause", () => {
    expect(purgeResult(url, at, reply({ optimizer_cache: "not_cleared", cache_path: "this" }), false).text).toBe(
      `${opened} Stored page and optimized files: not removed yet; a copy stored before this purge is not served again.`,
    );
  });

  it("a host the configuration does not spell out: the line is opened for this cache path", () => {
    expect(purgeResult(url, at, reply({ optimizer_cache: "not_cleared", cache_path: "unknown" }), false).text).toBe(
      `For hosts on this console's cache path: purged ${url} at 14:02. Rewritten copy and rewrite results: cleared. ` +
        "Stored page and optimized files: not removed yet; a copy stored before this purge is not served again.",
    );
  });

  it("a host on another cache path: where to purge it, with no claim either way", () => {
    const r = purgeResult(url, at, reply({ optimizer_cache: "not_cleared", cache_path: "other" }), false);
    expect(r.text).toBe(`${url}: its host is on another cache path of this server. Purge it from that host's console.`);
    expect(r.text).not.toMatch(/cleared|nothing|\d\d:\d\d/);
  });

  it("another cache path whose optimizer's part failed keeps the failure", () => {
    const r = purgeResult(
      url,
      at,
      { success: false, error: "The optimizer did not answer.", rewrite: "cleared", optimizer_cache: "failed", cache_path: "other" },
      false,
    );
    expect(r).toEqual({
      text:
        `${url}: its host is on another cache path of this server. Purge it from that host's console. ` +
        "Stored page and optimized files: could not be cleared: The optimizer did not answer.",
      ok: false,
    });
  });

  it("an entire-cache purge that cleared the rewrite cache but not the stored pages says both", () => {
    const half = { success: false, error: "The optimizer did not answer.", rewrite: "cleared", optimizer_cache: "failed", cache_path: "unknown" } as const;
    expect(purgeResult("*", at, half, false)).toEqual({
      text:
        "Entire cache purged only in part at 14:02. Rewrite cache: cleared. Stored pages: could not be cleared: The " +
        "optimizer did not answer. Optimized files: not removed yet; a file stored before this purge is not served again.",
      ok: false,
    });
    expect(purgeResult("https://x/*", at, half, false).text).toMatch(/^Entire cache purged only in part at 14:02 \("https:\/\/x\/\*" ends in \*\)\. Rewrite cache: cleared\. /);
  });

  it("the optimizer's cache could not be cleared: its reason, as a failure", () => {
    const r = purgeResult(
      url,
      at,
      { success: false, error: "The optimizer did not answer.", rewrite: "cleared", optimizer_cache: "failed", cache_path: "this" },
      false,
    );
    expect(r).toEqual({
      text: `${opened} Stored page and optimized files: could not be cleared: The optimizer did not answer.`,
      ok: false,
    });
  });

  it("the entire cache: never the cache path, which a * purge answers as unknown", () => {
    const all = reply({ optimizer_cache: "cleared", cache_path: "unknown" });
    expect(purgeResult("*", at, all, false).text).toBe(
      "Entire cache purged at 14:02. Rewrite cache and stored pages: cleared. Optimized files: not removed yet; " +
        "a file stored before this purge is not served again.",
    );
    // The stored pages as the module answered for them: never "cleared" when they were not.
    expect(purgeResult("*", at, reply({ optimizer_cache: "not_cleared", cache_path: "unknown" }), false).text).toBe(
      "Entire cache purged at 14:02. Rewrite cache: cleared. Stored pages: not removed yet; a page stored before this purge is not served again. " +
        "Optimized files: not removed yet; a file stored before this purge is not served again.",
    );
    expect(purgeResult("*", at, reply({ optimizer_cache: "none_stored", cache_path: "unknown" }), false).text).toBe(
      "Entire cache purged at 14:02. Rewrite cache: cleared. Stored pages: none stored. " +
        "Optimized files: not removed yet; a file stored before this purge is not served again.",
    );
    expect(purgeResult("*", at, reply({ cache_path: "unknown" }), false).text).toContain("Stored pages: not removed yet; a page stored before this purge is not served again.");
    // A typed URL ending in * purged everything, as the confirmation said.
    expect(purgeResult(" https://x/* ", at, all, false).text).toMatch(/^Entire cache purged at 14:02 \("https:\/\/x\/\*" ends in \*\)\. /);
    expect(purgeResult("*", at, all, true).text).toBe("Entire cache purged at 14:02. Rewrite cache: cleared.");
  });

  it("a refused purge says so with the module's reason", () => {
    expect(purgeResult(url, at, { success: false, error: "Purging not enabled." }, false)).toEqual({
      text: "Could not purge. Purging not enabled.",
      ok: false,
    });
    expect(purgeResult(url, at, { success: false, error: "boom", rewrite: "failed", optimizer_cache: "not_cleared", cache_path: "this" }, false).text).toBe(
      "Could not purge. boom",
    );
  });

  it("no optimizer configured: the module's part only, whatever the answer says of the optimizer's cache", () => {
    expect(purgeResult(url, at, reply({ optimizer_cache: "not_cleared", cache_path: "this" }), true)).toEqual({ text: opened, ok: true });
  });
});

describe("what a purge clears", () => {
  it("the whole-server console, with an optimizer", () => {
    expect(purgeReach({ wholeServer: true, noOptimizer: false, hostServes: null })).toEqual([
      PURGE_TEXT.always,
      PURGE_TEXT.optimizedFiles,
      PURGE_TEXT.whereServing,
      PURGE_TEXT.cachePath,
      PURGE_TEXT.resultSays,
      "A purge does not reach a CDN or a browser, and it takes one URL, not a pattern. A URL ending in * purges the entire cache.",
    ]);
  });

  it("a per-host console: optimized files whatever the mode, then the stored page from the configured mode", () => {
    expect(purgeReach({ wholeServer: false, noOptimizer: false, hostServes: true })).toEqual([
      PURGE_TEXT.always,
      "On every host that shares this console's cache path and uses the optimizer, it also clears the URL's optimized " +
        "files: a file stored before the purge is not served again.",
      "On this host the HTML cache is set to serve, so a purge also clears the stored page.",
      PURGE_TEXT.resultSays,
      PURGE_TEXT.reach,
    ]);
    expect(purgeReach({ wholeServer: false, noOptimizer: false, hostServes: false })).toEqual([
      PURGE_TEXT.always,
      PURGE_TEXT.optimizedFiles,
      "On this host the HTML cache is not set to serve, so it serves no stored page and a purge clears none.",
      PURGE_TEXT.resultSays,
      PURGE_TEXT.reach,
    ]);
    // The mode not read yet: what applies where the HTML cache serves.
    expect(purgeReach({ wholeServer: false, noOptimizer: false, hostServes: null })).toEqual([
      PURGE_TEXT.always,
      PURGE_TEXT.optimizedFiles,
      PURGE_TEXT.whereServing,
      PURGE_TEXT.resultSays,
      PURGE_TEXT.reach,
    ]);
  });

  it("with an optimizer, no text says optimized files wait for a freshness time", () => {
    for (const wholeServer of [true, false]) {
      for (const hostServes of [true, false, null]) {
        for (const text of purgeReach({ wholeServer, noOptimizer: false, hostServes })) {
          expect(text).not.toMatch(/freshness|24 hours|optimized files are not cleared/i);
        }
      }
    }
  });

  it("no optimizer: nothing about stored pages, optimized files or freshness times", () => {
    const reach = purgeReach({ wholeServer: true, noOptimizer: true, hostServes: null });
    expect(reach).toEqual([PURGE_TEXT.always, PURGE_TEXT.cachePath, PURGE_TEXT.resultSays, `${PURGE_TEXT.reach} ${PURGE_TEXT.reachWildcard}`]);
    for (const text of [...reach, purgeAllHint(true), purgeAllConfirm(true)]) {
      expect(text).not.toMatch(/stored page|optimized files|freshness|24 hours/i);
    }
  });

  it("the field hint, the per-host line and the entire-cache texts", () => {
    expect(purgeFieldHint(true)).toBe("One full URL, with http or https, as visitors request it. A URL ending in * purges the entire cache.");
    expect(purgeFieldHint(false)).toBe("One full URL, with http or https, as visitors request it.");
    expect(perHostPurgeLine("site-a.test")).toBe(
      "This console purges URLs of site-a.test. Purge the entire cache from the whole-server console.",
    );
    expect(purgeAllConfirm(false)).toMatch(/^Purge the entire cache\? Rewritten files, rewrite results and stored pages are cleared/);
    expect(purgeAllHint(false)).toMatch(/^Clears the rewrite cache and stored pages for every host/);
    // A purge of everything: what is not removed yet is still never served again.
    for (const text of [purgeAllHint(false), purgeAllConfirm(false)]) {
      expect(text).toMatch(/Optimized files are not removed yet, but a file stored before the purge is not served again\.$/);
      expect(text).not.toMatch(/freshness time/);
    }
  });
});

// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.

import { describe, expect, it } from "vitest";
import { parsePurgeSet, purgedText, purgesEntireCache, wildcardConfirmText } from "./purge";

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
});

describe("purge wording", () => {
  it("a trailing * purges the entire cache, whatever comes before it", () => {
    expect(purgesEntireCache("*")).toBe(true);
    expect(purgesEntireCache(" https://x.example/* ")).toBe(true);
    expect(purgesEntireCache("https://x.example/a.css")).toBe(false);
    expect(purgesEntireCache("https://x.example/*.css")).toBe(false);
  });

  it("names the text typed in the question, and the purge in the answer", () => {
    expect(wildcardConfirmText(" https://x/* ")).toBe(
      '"https://x/*" ends in *, which purges the entire cache, not only matching URLs. Continue?',
    );
    const at = new Date(2026, 11, 15, 14, 2, 10).getTime();
    expect(purgedText("https://x/a.css", at)).toBe("Purged https://x/a.css at 14:02:10. It is fetched again on the next request.");
    expect(purgedText("*", at)).toBe("Purged the entire cache at 14:02:10.");
    // A typed URL ending in * purged everything, as the confirmation said: never "Purged https://x/*".
    expect(purgedText(" https://x/* ", at)).toBe('Purged the entire cache at 14:02:10 ("https://x/*" ends in *).');
  });
});

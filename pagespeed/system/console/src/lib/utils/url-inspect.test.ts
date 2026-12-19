// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.

import { describe, expect, it } from "vitest";
import { ApiError, UnavailableError } from "$lib/api/client";
import { WEBSITE } from "$lib/data/product-facts-console";
import type { CacheEntryResponse, DaemonCooldownEntry } from "$lib/api/types";
import {
  INSPECT_INPUT_HELP,
  CHECK_READ,
  cacheHolds,
  checkCommand,
  clientSentence,
  counterReasons,
  lookupUserAgent,
  cooldownFor,
  isPageUrl,
  pageCheckLinks,
  pageFixSnippets,
  withQueryParameter,
  cooldownText,
  inspectHrefForLink,
  inspectTarget,
  logsHrefFor,
  lookupIsFinal,
  moduleLookup,
  urlReasons,
  urlVerdict,
  wayBack,
  type ModuleLookup,
  type UrlVerdictInput,
  wholeServerLine,
} from "./url-inspect";
import { toVariantRows } from "./url-detail";
import { computeUrlStatus } from "./url-status";

const KEY = { url: "/img/hero.png?v=2", host: "www.example.test", scheme: "https" } as const;
const fulfilled = <T>(value: T): PromiseSettledResult<T> => ({ status: "fulfilled", value });
const rejected = <T>(reason: unknown): PromiseSettledResult<T> => ({ status: "rejected", reason });

describe("the pasted URL", () => {
  it("a full URL becomes its inspect page: path and query, host without port, scheme", () => {
    const target = inspectTarget("  https://WWW.Example.test:8443/img/hero.png?v=2#top \n");
    expect(target).toEqual({
      ok: true,
      key: KEY,
      href: "#/urls/detail?url=%2Fimg%2Fhero.png%3Fv%3D2&host=www.example.test&scheme=https",
    });
  });

  it("a bare host is the site's root", () => {
    const target = inspectTarget("http://site-a.test");
    expect(target.ok && target.key).toEqual({ url: "/", host: "site-a.test", scheme: "http" });
  });

  it("anything that is not a full http(s) URL is refused with what is expected, never guessed", () => {
    for (const text of ["", "   ", "/img/hero.png", "www.example.test/hero.png", "ftp://example.test/a", "javascript:alert(1)", "https://"]) {
      expect(inspectTarget(text), text).toEqual({ ok: false, message: INSPECT_INPUT_HELP });
    }
  });

  it("links to the log entries that name the URL, at every level", () => {
    expect(logsHrefFor(KEY, "module")).toBe(
      "#/logs?source=module&level=debug&q=https%3A%2F%2Fwww.example.test%2Fimg%2Fhero.png%3Fv%3D2",
    );
    expect(logsHrefFor(KEY, "optimizer")).toContain("source=optimizer");
  });

  it("a URL in a log line has an inspect page; anything else has none", () => {
    expect(inspectHrefForLink("https://www.example.test/a.css")).toBe(
      "#/urls/detail?url=%2Fa.css&host=www.example.test&scheme=https",
    );
    expect(inspectHrefForLink("mailto:someone@example.test")).toBeNull();
    // The product's own website (the documentation link in a message) is never the operator's URL.
    expect(inspectHrefForLink(`${WEBSITE}/docs/admin-console/#access-control`)).toBeNull();
    // Its www. name too.
    const www = new URL(WEBSITE);
    www.hostname = `www.${www.hostname.replace(/^www\./, "")}`;
    expect(inspectHrefForLink(`${www.origin}/docs/admin-console/`)).toBeNull();
    expect(inspectHrefForLink("not a url")).toBeNull();
  });
});

describe("the module's half", () => {
  const dump = (ok: boolean) =>
    `Metadata cache key:rname/ic_abc/https://www.example.test/x.png\ncache_ok:${ok}\ncan_revalidate:false\npartitions is NULL\n`;

  it("reads the module's lookup answer", () => {
    expect(moduleLookup(fulfilled<CacheEntryResponse>({ url: "", value: dump(true) })).kind).toBe("current");
    expect(moduleLookup(fulfilled<CacheEntryResponse>({ url: "", value: dump(false) })).kind).toBe("not-current");
    const original = moduleLookup(fulfilled<CacheEntryResponse>({ url: "", value: "Unable to decode resource." }));
    expect(original.kind).toBe("original-url");
    expect(original.text).toBe("The module's lookup answers only for rewritten URLs.");
  });

  it("an answer without a result is said, never read as a result", () => {
    expect(moduleLookup(undefined).kind).toBe("no-answer");
    expect(moduleLookup(fulfilled({ caches: [] } as unknown as CacheEntryResponse)).kind).toBe("no-answer");
    expect(moduleLookup(fulfilled(null as unknown as CacheEntryResponse)).kind).toBe("no-answer");
    for (const value of ["something new", "Invalid URL", ""]) {
      expect(moduleLookup(fulfilled<CacheEntryResponse>({ url: "", value })).kind, value).toBe("no-answer");
    }
    // A failed or busy read has no result either, and no transport text reaches the sentence.
    for (const reason of [new ApiError(500, "boom"), new ApiError(429, "busy"), new Error("network")]) {
      const view = moduleLookup(rejected(reason));
      expect(view.kind).toBe("no-answer");
      expect(view.text).not.toMatch(/HTTP|boom|busy|network/);
    }
  });

  it("names a refusal", () => {
    expect(moduleLookup(rejected(new ApiError(403, "URL belongs to another host; use that host's console"))).kind).toBe("other-host");
    // A lookup that is turned off has no result; the page says so without a transport error.
    expect(moduleLookup(rejected(new UnavailableError(403, "Forbidden", "/cache?url"))).kind).toBe("no-answer");
  });

  it("an answer that cannot change is final; the others are asked again", () => {
    expect(["current", "not-current", "original-url", "other-host", "no-answer"].filter((k) => lookupIsFinal(k as never))).toEqual([
      "original-url",
      "other-host",
    ]);
  });
});

describe("the optimizer's half", () => {
  const COOLDOWNS: DaemonCooldownEntry[] = [
    { url: "/img/hero.png?v=2", hostname: "other.example.test", scheme: "https", reason: "write_failure" },
    { url: "/img/hero.png?v=2", hostname: "www.example.test", scheme: "http", reason: "revalidation" },
    { url: "/img/hero.png?v=2", hostname: "www.example.test", scheme: "https", reason: "processing", remaining_seconds: 41.6 },
  ];

  it("finds the cooldown of exactly this URL: path, host and scheme", () => {
    expect(cooldownFor(COOLDOWNS, KEY)).toBe(COOLDOWNS[2]);
    expect(cooldownFor(COOLDOWNS, { ...KEY, url: "/img/hero.png" })).toBeNull();
    expect(cooldownFor([], KEY)).toBeNull();
  });

  it("says a cooldown with what it knows, and nothing it does not", () => {
    expect(cooldownText(COOLDOWNS[2])).toBe("On hold (Processing), 42 s remaining.");
    // A code the console has no words for is printed as it is; anything else is left out.
    expect(cooldownText({ reason: "made_up", remaining_seconds: Number.NaN })).toBe("On hold (made_up).");
    expect(cooldownText({ reason: "Not a code!" })).toBe("On hold.");
    expect(cooldownText({ remaining_seconds: -3 })).toBe("On hold, 0 s remaining.");
  });

  it("says a long cooldown in minutes or hours, as the console's other sentences do", () => {
    expect(cooldownText({ reason: "write_failure", remaining_seconds: 125 })).toBe("On hold (Write failed), 2 min remaining.");
    expect(cooldownText({ remaining_seconds: 7300 })).toBe("On hold, 2 h remaining.");
  });

  it("a page without the optimizer's record says what the whole-server console adds, or that there is no optimizer", () => {
    expect(wholeServerLine(false)).toEqual({ text: "The whole-server console adds the optimizer's record of this URL.", link: true });
    expect(wholeServerLine(true)).toEqual({
      text: "No optimizer is configured for this server; the module optimizes on its own. The module's answer is the whole answer.",
      link: false,
    });
  });
});

describe("the reasons", () => {
  it("lists every usual reason once, each with a documentation link on the product site", () => {
    const reasons = urlReasons(null);
    expect(reasons.map((r) => r.id)).toEqual([
      "not-requested",
      "not-cacheable",
      "host-not-authorized",
      "original-kept",
    ]);
    for (const reason of reasons) {
      expect(reason.evidence, reason.id).toBeNull();
      expect(reason.title, reason.id).not.toBe("");
      expect(reason.text, reason.id).toMatch(/\.$/);
      expect(reason.doc.label, reason.id).not.toBe("");
      expect(reason.doc.href, reason.id).toMatch(/^https:\/\/[a-z.]+\/docs\/[a-z-]+\/(#[a-z0-9-]+)?$/);
    }
    expect(new Set(reasons.map((r) => r.doc.href)).size).toBe(reasons.length);
  });

  const rowsOf = (alternates: Record<string, unknown>[]) => toVariantRows({ alternates });
  const NONE_SMALLER = rowsOf([
    { is_sentinel: false, format: "original", content_type: "image", size: 45210, original_size: 45210 },
    { is_sentinel: false, format: "webp", content_type: "image", size: 46000, original_size: 45210 },
  ]);

  it("variants none of which is smaller are evidence the URL was tried and kept: that reason comes first", () => {
    const reasons = urlReasons({ reason: "made_up", remaining_seconds: 42 }, NONE_SMALLER);
    expect(reasons[0]).toMatchObject({ id: "original-kept", evidence: "On hold (made_up), 42 s remaining." });
    expect(reasons).toHaveLength(4);
    expect(reasons.slice(1).every((r) => r.evidence === null)).toBe(true);
    expect(urlReasons(null, NONE_SMALLER)[0]).toMatchObject({
      id: "original-kept",
      evidence: "No stored variant is smaller than the original.",
    });
  });

  it("a cooldown alone is no evidence of a try: the optimizer may be working on the URL now", () => {
    expect(urlReasons({ reason: "processing", remaining_seconds: 42 }).every((r) => r.evidence === null)).toBe(true);
    const smaller = rowsOf([{ is_sentinel: false, format: "webp", content_type: "image", size: 30000, original_size: 45210 }]);
    expect(urlReasons({ reason: "write_failure" }, smaller).every((r) => r.evidence === null)).toBe(true);
  });
});

describe("the verdict", () => {
  const variant = (over: Record<string, unknown>) => ({
    is_sentinel: false, format: "original", encoding: "identity", content_type: "image", hit_count: 0, ...over,
  });
  const record = (alternates: Record<string, unknown>[]) => {
    const rows = toVariantRows({ alternates });
    return { rows, status: computeUrlStatus(rows.map((r) => r.raw)) };
  };
  const look = (kind: Parameters<typeof moduleLookup>[0] | ModuleLookup) =>
    kind !== undefined && "kind" in kind ? kind : moduleLookup(kind);
  const input = (over: Partial<Omit<UrlVerdictInput, "lookup">> & { lookup?: ModuleLookup }): UrlVerdictInput => ({
    record: null, notInIndex: false, access: "read", cooldown: null, lookup: look(undefined), ...over,
  });
  const line = (over: Parameters<typeof input>[0]) => {
    const v = urlVerdict(input(over));
    const kind = {
      "Optimized.": "optimized",
      "Being optimized now.": "processing",
      "On hold.": "on-hold",
      "Being rechecked.": "rechecking",
      "Stored, not smaller.": "kept",
      "Stored page.": "stored-page",
      "No record returned.": "no-record-returned",
      "No record found.": "no-record-found",
      "No record.": "no-record",
      "Unknown.": "unknown",
    }[v.word];
    return [kind, v.word + v.text];
  };
  const dump = (partitions: string) =>
    moduleLookup(fulfilled<CacheEntryResponse>({ url: "", value: `Metadata cache key:k\ncache_ok:true\ncan_revalidate:false\n${partitions}\n` }));
  const OPTIMIZED = dump('partitions:partition {\n  url: "https://www.example.test/a.css.pagespeed.cf.x.css"\n  input {\n    url: "https://www.example.test/a.css"\n  }\n}\n');
  const KEPT = dump('partitions:partition {\n  optimizable: false\n  input {\n    url: "https://www.example.test/a.css"\n  }\n}\n');
  const SILENT = dump("partitions is NULL");
  const NOT_CURRENT = moduleLookup(fulfilled<CacheEntryResponse>({ url: "", value: "cache_ok:false\n" }));
  const ORIGINAL = moduleLookup(fulfilled<CacheEntryResponse>({ url: "", value: "Unable to decode resource." }));
  const OTHER_HOST = moduleLookup(rejected(new ApiError(403, "HTTP 403: URL belongs to another host; use that host's console")));

  it("reads what a current module result did, never an input's url", () => {
    expect(OPTIMIZED.outcome).toBe("optimized");
    expect(KEPT.outcome).toBe("kept");
    expect(SILENT.outcome).toBeNull();
    expect(KEPT.kind).toBe("current");
  });

  it("a URL that spells cache_ok:true does not make a stale entry current", () => {
    const stale = moduleLookup(
      fulfilled<CacheEntryResponse>({
        url: "",
        value: 'Metadata cache key:rname/cf/https://www.example.test/x?cache_ok:true@_\ncache_ok:false\ncan_revalidate:false\npartitions:partition {\n  url: "https://www.example.test/x.pagespeed.cf.a.css"\n}\n',
      }),
    );
    expect(stale.kind).toBe("not-current");
    expect(line({ access: "none", lookup: stale })[0]).toBe("no-record");
  });

  it("a variant whose metadata could not be read is no evidence either way", () => {
    const fallback = record([variant({ size: 45210, flags: 0, content_type: "" })]);
    expect(line({ record: fallback })).toEqual(["unknown", "Unknown. The optimizer's record could not be read."]);
  });

  it("a worker variant that is no smaller names no saving", () => {
    const same = record([variant({ format: "jpeg", flags: 2, size: 45210, original_size: 45210, hit_count: 4 })]);
    expect(line({ record: same })).toEqual(["optimized", "Optimized."]);
  });

  it("an optimized URL names what the most-served variant saves and how it looks", () => {
    const hero = record([
      variant({ size: 45210, original_size: 45210, hit_count: 128 }),
      variant({ format: "webp", size: 30984, original_size: 45210, hit_count: 1042, ssimulacra2_score: 92.5 }),
      variant({ format: "avif", size: 28120, original_size: 45210, hit_count: 88, ssimulacra2_score: 87.1 }),
    ]);
    expect(line({ record: hero })).toEqual([
      "optimized",
      "Optimized. Browsers that accept WebP get 30.3 KB instead of 44.2 KB, 31.5% smaller. Visual quality 92.5 (good).",
    ]);
  });

  it("names the clients a single copy is for, and never one class for a format with several copies", () => {
    const mobile = record([
      variant({ size: 45210, original_size: 45210, hit_count: 1 }),
      variant({ format: "avif", size: 28120, original_size: 45210, hit_count: 88, viewport: "mobile", density: "2x+", save_data: true }),
    ]);
    expect(line({ record: mobile })[1]).toBe(
      "Optimized. Mobile browsers on high-density screens with data saver that accept AVIF get 27.5 KB instead of 44.2 KB, 37.8% smaller.",
    );
    const two = record([
      variant({ size: 45210, original_size: 45210, hit_count: 1 }),
      variant({ format: "webp", size: 30984, original_size: 45210, hit_count: 9, viewport: "desktop", density: "1x" }),
      variant({ format: "webp", size: 20000, original_size: 45210, hit_count: 2, viewport: "mobile", density: "2x+" }),
    ]);
    expect(line({ record: two })[1]).toBe("Optimized. The most-served WebP copy is 30.3 KB instead of 44.2 KB, 31.5% smaller.");
  });

  it("the optimizer's real shape: the original is a sentinel, one variant alone is optimized", () => {
    const real = record([
      { alternate_id: 12, size: 45210, is_sentinel: true, sentinel_name: "original_content" },
      variant({ format: "webp", size: 30984, original_size: 45210, hit_count: 13, ssimulacra2_score: 60 }),
    ]);
    expect(line({ record: real })[1]).toBe(
      "Optimized. Browsers that accept WebP get 30.3 KB instead of 44.2 KB, 31.5% smaller. Visual quality 60.0 (acceptable).",
    );
  });

  it("a re-encode in the origin's own format is optimized, and goes to every browser", () => {
    const jpeg = record([
      variant({ size: 45210, original_size: 45210, flags: 0, hit_count: 3 }),
      variant({ format: "jpeg", flags: 2, size: 30984, original_size: 45210, hit_count: 9 }),
    ]);
    expect(jpeg.status).toBe("partial");
    expect(line({ record: jpeg })[1]).toBe("Optimized. Browsers get 30.3 KB instead of 44.2 KB, 31.5% smaller.");
  });

  it("a compressed text variant names its encoding; without sizes the word stands alone", () => {
    const css = record([
      variant({ content_type: "css", size: 9000, original_size: 9000 }),
      variant({ content_type: "css", encoding: "brotli", size: 2000, original_size: 9000, hit_count: 5 }),
    ]);
    expect(line({ record: css })[1]).toBe("Optimized. Browsers that accept brotli get 1.95 KB instead of 8.79 KB, 77.8% smaller.");
    expect(line({ record: record([variant({ format: "avif" }), variant({ format: "webp" })]) })[1]).toBe("Optimized.");
  });

  it("the module's result counts as optimized only when it says so", () => {
    expect(line({ access: "not-here", lookup: OPTIMIZED })).toEqual([
      "optimized",
      "Optimized. The module rewrote it.",
    ]);
    expect(line({ access: "none", lookup: KEPT })).toEqual(["kept", "Stored, not smaller. The module tried it and kept the original."]);
    expect(line({ access: "none", lookup: SILENT })).toEqual([
      "unknown",
      "Unknown. The module's result does not say.",
    ]);
  });

  it("a hold is said by its reason, in the console's time words", () => {
    expect(line({ notInIndex: true, cooldown: { reason: "processing", remaining_seconds: 42 } })).toEqual([
      "processing",
      "Being optimized now. Check again in 42 s.",
    ]);
    expect(line({ notInIndex: true, cooldown: { reason: "processing", remaining_seconds: 125 } })[1]).toBe(
      "Being optimized now. Check again in 2 min.",
    );
    expect(line({ notInIndex: true, cooldown: { reason: "write_failure", remaining_seconds: 42 } })).toEqual([
      "on-hold",
      "On hold. The optimizer could not store the result. It tries again in 42 s.",
    ]);
    expect(line({ notInIndex: true, cooldown: { reason: "revalidation" } })).toEqual([
      "rechecking",
      "Being rechecked. The optimizer holds it for a few seconds before it looks at the page again, for example while the page's CSS is not yet cached.",
    ]);
    // No time to give: the sentence that needs one is left out.
    expect(line({ cooldown: { reason: "processing" } })[1]).toBe("Being optimized now.");
    expect(line({ cooldown: { reason: "write_failure" } })[1]).toBe("On hold. The optimizer could not store the result.");
    // Any other reason: the plain cooldown, its code printed.
    expect(line({ cooldown: { reason: "made_up", remaining_seconds: 60 } })[1]).toBe(
      "On hold. Reason: made_up, 1 min remaining.",
    );
    expect(line({ cooldown: { remaining_seconds: 60 } })[1]).toBe("On hold. 1 min remaining.");
    expect(line({ cooldown: {} })[1]).toBe("On hold.");
  });

  it("only a stored result that failed links to the optimizer log; no hold with a known reason lists the general reasons", () => {
    const v = (reason: string) => urlVerdict(input({ cooldown: { reason, remaining_seconds: 5 } }));
    expect(v("write_failure")).toMatchObject({ logLink: true, reasons: false, level: "info" });
    expect(v("processing")).toMatchObject({ logLink: false, reasons: false, level: "info" });
    expect(v("revalidation")).toMatchObject({ logLink: false, reasons: false });
  });

  it("a listed URL whose record did not come back says so for this time only, and lists no reasons", () => {
    const v = urlVerdict(input({ notInIndex: true, listed: true }));
    expect([v.word, v.level, v.reasons]).toEqual(["No record returned.", "neutral", false]);
    expect(v.word + v.text).toBe(
      "No record returned. The URL index lists this URL, but no record came back for it this time. Look again in a moment.",
    );
    expect(v.text).not.toMatch(/removed|never stored/);
  });

  it("a pasted address the console could not complete never reads as 'not optimized yet'", () => {
    expect(line({ notInIndex: true, siteCheck: "unresolved" })).toEqual([
      "no-record-found",
      "No record found. A pasted address can miss a stored URL on this server. Open it from URLs to be sure.",
    ]);
    expect(line({ notInIndex: true, siteCheck: "could-not-check" })).toEqual([
      "unknown",
      "Unknown. Could not check the URL index. Try again.",
    ]);
    // A complete key that misses, and the module answered that it has no result: neither half holds a record of it.
    expect(line({ notInIndex: true, lookup: look({ status: "fulfilled", value: { url: "", value: "cache_ok:false\n" } }) })).toEqual([
      "no-record",
      "No record. The optimizer returned no record for this URL, and the module has no up-to-date rewritten copy of it. Check the spelling, request it once through this server, then press Refresh.",
    ]);
    // The module did not answer, or does not look up this URL: only the optimizer is named.
    for (const lookup of [look(undefined), look({ status: "fulfilled", value: { url: "", value: "Unable to decode resource." } })]) {
      expect(line({ notInIndex: true, lookup })).toEqual([
        "no-record",
        "No record. The optimizer returned no record for this URL. Check the spelling, request it once through this server, then press Refresh.",
      ]);
    }
    // A URL the list links to whose record misses for a moment never reads as unseen.
    expect(line({ notInIndex: true, listed: true })[1]).toMatch(/^No record returned\. /);
  });

  it("an empty record is no evidence either way", () => {
    expect(line({ record: record([]) })).toEqual(["unknown", "Unknown. The optimizer's record for it is empty."]);
  });


  it("a record without a smaller copy is stored, not smaller; a URL neither half knows has no record", () => {
    expect(line({ record: record([variant({ size: 1 }), variant({ size: 2 })]) })).toEqual([
      "kept",
      "Stored, not smaller. The optimizer holds no smaller copy of it.",
    ]);
    expect(line({ record: record([{ is_sentinel: true, sentinel_name: "content_hash" }]) })[1]).toBe(
      "Stored, not smaller. The optimizer holds no smaller copy of it.",
    );
    expect(line({ notInIndex: true, lookup: ORIGINAL })[0]).toBe("no-record");
    expect(line({ access: "none", lookup: NOT_CURRENT })[1]).toBe(
      "No record. The module has no up-to-date rewritten copy of this URL.",
    );
  });

  it("a page the HTML cache holds says what is stored", () => {
    const page = record([
      variant({ content_type: "html", size: 9000, original_size: 9000 }),
      variant({ content_type: "html", encoding: "gzip", size: 3000, original_size: 9000 }),
      { is_sentinel: true, sentinel_name: "agent_markdown", size: 2000 },
    ]);
    expect(line({ record: page })).toEqual([
      "stored-page",
      "Stored page. The HTML cache holds this page, 2 copies, and a Markdown copy for AI agents.",
    ]);
    expect(line({ record: record([variant({ content_type: "html" })]) })[1]).toBe("Stored page. The HTML cache holds this page.");
    expect(urlVerdict(input({ record: page })).reasons).toBe(false);
  });

  it("the state table: every input lands on one of the nine states or unknown, never on 'not optimized yet'", () => {
    const table: Array<[Parameters<typeof input>[0], string]> = [
      [{ record: record([variant({ format: "webp", size: 1, original_size: 2 })]) }, "Optimized."],
      [{ cooldown: { reason: "processing" } }, "Being optimized now."],
      [{ notInIndex: true, cooldown: { reason: "processing" } }, "Being optimized now."],
      [{ cooldown: { reason: "write_failure" } }, "On hold."],
      [{ cooldown: { reason: "revalidation" } }, "Being rechecked."],
      [{ record: record([variant({ size: 2, original_size: 2 })]) }, "Stored, not smaller."],
      [{ record: record([variant({ content_type: "html" })]) }, "Stored page."],
      [{ notInIndex: true, listed: true }, "No record returned."],
      [{ notInIndex: true, siteCheck: "unresolved" }, "No record found."],
      [{ notInIndex: true }, "No record."],
      [{ access: "unreadable" }, "Unknown."],
      [{ access: "not-answering" }, "Unknown."],
    ];
    for (const [over, word] of table) expect(urlVerdict(input(over)).word, JSON.stringify(over)).toBe(word);
    expect(new Set(table.map(([, w]) => w)).size).toBe(10);
  });

  it("the usual reasons follow only with evidence the URL was seen and kept", () => {
    expect(urlVerdict(input({ record: record([variant({ size: 2, original_size: 2 })]) })).reasons).toBe(true);
    expect(urlVerdict(input({ cooldown: { reason: "made_up" } })).reasons).toBe(true);
    for (const over of [{ notInIndex: true }, { notInIndex: true, siteCheck: "unresolved" as const }, { access: "unreadable" as const }])
      expect(urlVerdict(input(over)).reasons, JSON.stringify(over)).toBe(false);
  });

  it("unknown always says why: the record out of reach here, or what the module could not say", () => {
    expect(line({ access: "not-here", lookup: NOT_CURRENT })).toEqual([
      "unknown",
      "Unknown. The optimizer's record is on the whole-server console.",
    ]);
    expect(line({ access: "not-answering", lookup: NOT_CURRENT })[1]).toBe("Unknown. The optimizer is not answering.");
    expect(line({ access: "unreadable", lookup: ORIGINAL })[1]).toBe("Unknown. The optimizer's record could not be read.");
    expect(line({ access: "none", lookup: ORIGINAL })[1]).toBe(
      "Unknown. The module's lookup answers only for rewritten URLs, and no optimizer is configured.",
    );
    expect(line({ access: "none", lookup: OTHER_HOST })[1]).toBe(
      "Unknown. This URL belongs to another host; that host's console answers for it.",
    );
    expect(line({ access: "none" })[1]).toBe("Unknown. The module did not answer the lookup.");
  });
});

describe("what the cache holds", () => {
  const rows = (alternates: Record<string, unknown>[]) => toVariantRows({ alternates });
  const lookupOf = (value: string) => moduleLookup(fulfilled<CacheEntryResponse>({ url: "", value }));
  const CURRENT = lookupOf('cache_ok:true\npartitions:partition {\n  url: "https://www.example.test/a.css.pagespeed.cf.x.css"\n}\n');
  const STALE = lookupOf("cache_ok:false\n");
  const ORIGINAL = lookupOf("Unable to decode resource.");
  const REWRITTEN = "https://www.example.test/a.css.pagespeed.cf.x.css";
  const base = {
    url: "https://www.example.test/hero.png",
    rows: null,
    notInIndex: false,
    access: "read" as const,
    recordError: null,
    lookup: ORIGINAL,
    lookupError: null,
  };
  const said = (over: Partial<Parameters<typeof cacheHolds>[0]>) =>
    Object.fromEntries(cacheHolds({ ...base, ...over }).map((r) => [r.id, `${r.state}${r.text ? ` ${r.text}` : ""}`]));

  it("has four rows in order, the optimizer's two from its record", () => {
    const hero = rows([
      { is_sentinel: true, sentinel_name: "original_content", size: 45210 },
      { is_sentinel: false, format: "webp", content_type: "image", size: 30000, original_size: 45210 },
      { is_sentinel: false, format: "avif", content_type: "image", size: 28000, original_size: 45210 },
    ]);
    expect(cacheHolds({ ...base, rows: hero }).map((r) => r.label)).toEqual([
      "Stored page",
      "Optimized files",
      "Rewrite result",
      "Rewritten file",
    ]);
    expect(said({ rows: hero })).toEqual({
      "stored-page": "Not found.",
      "optimized-files": "Found. 2 optimized copies (WebP, AVIF).",
      "rewrite-result": "Not applicable: the module's lookup answers only for rewritten URLs.",
      "rewritten-file": "Not applicable: the module's lookup answers only for rewritten URLs.",
    });
    const page = rows([{ is_sentinel: false, format: "original", content_type: "html", size: 9000 }]);
    expect(said({ rows: page })["stored-page"]).toBe("Found. The HTML cache holds this page.");
    expect(said({ rows: page })["optimized-files"]).toBe("Not found.");
    expect(said({ rows: rows([{ is_sentinel: true, sentinel_name: "original_content", size: 1 }]) })["optimized-files"]).toBe(
      "Not found. Only the original is stored.",
    );
  });

  it("names where the record is when it is not read here", () => {
    const perHost = cacheHolds({ ...base, access: "not-here" });
    expect(perHost.slice(0, 2).map((r) => [r.state, r.wholeServer])).toEqual([
      ["Open it on the whole-server console.", true],
      ["Open it on the whole-server console.", true],
    ]);
    expect(said({ notInIndex: true })["stored-page"]).toBe("Not found.");
    expect(said({ access: "none" })["optimized-files"]).toBe("Not applicable: no optimizer is configured.");
    const failed = said({ access: "unreadable", recordError: new ApiError(500, "HTTP 500") })["stored-page"];
    expect(failed).toMatch(/^Not readable from this console\. \S/);
  });

  it("says a busy lookup as busy, apart from one that failed", () => {
    const busy = moduleLookup({ status: "rejected", reason: new ApiError(429, "HTTP 429") });
    expect(said({ url: REWRITTEN, lookup: busy, lookupError: new ApiError(429, "HTTP 429") })["rewrite-result"]).toBe(
      "The server is running another lookup; try again in a moment.",
    );
    const failed = moduleLookup({ status: "rejected", reason: new ApiError(500, "HTTP 500") });
    expect(said({ url: REWRITTEN, lookup: failed, lookupError: new ApiError(500, "HTTP 500") })["rewrite-result"]).toMatch(
      /^Not readable from this console\./,
    );
  });

  it("reads the module's lookup only for a rewritten URL", () => {
    expect(said({ url: REWRITTEN, lookup: CURRENT })).toMatchObject({
      "rewrite-result": "Found. The module has an up-to-date rewrite result for this URL.",
      "rewritten-file": "Found. The module has an up-to-date rewritten copy of this URL.",
    });
    expect(said({ url: REWRITTEN, lookup: STALE })).toMatchObject({
      "rewrite-result": "Not found.",
      "rewritten-file": "Not found. The module has no up-to-date rewritten copy of this URL.",
    });
    expect(said({ url: REWRITTEN, lookup: lookupOf("cache_ok:true\npartitions is NULL\n") })["rewritten-file"]).toBe(
      "Unknown. The module's answer does not show whether a rewritten copy exists.",
    );
    expect(said({ url: REWRITTEN, lookup: moduleLookup(undefined) })["rewrite-result"]).toBe(
      "No answer. The module did not answer the lookup.",
    );
    const error = new ApiError(500, "HTTP 500");
    expect(said({ url: REWRITTEN, lookup: moduleLookup(rejected(error)), lookupError: error })["rewrite-result"]).toMatch(
      /^Not readable from this console\. \S/,
    );
    // An original URL is never looked up as rewritten, whatever the module said.
    expect(said({ lookup: CURRENT })["rewrite-result"]).toBe("Not applicable: the module's lookup answers only for rewritten URLs.");
  });
});

describe("what this server's counters say", () => {
  const T = 1_790_000_000_000;
  const vars = (over: Record<string, number>) => ({ process_start_ms: T - 3_600_000, ...over });

  it("lists only the not-optimized reasons whose counter is above zero, in table order, with count and fix", () => {
    const rows = counterReasons(
      vars({ num_cache_control_not_rewritable_resources: 3, resource_url_domain_rejections: 12, css_filter_parse_failures: 0 }),
      T,
    );
    expect(rows.map((r) => [r.reason.id, r.count])).toEqual([
      ["domain", 12],
      ["not-safe", 3],
    ]);
    expect(rows.every((r) => (r.reason.fix ?? "").length > 0)).toBe(true);
  });

  it("is empty with no counter above zero, while the server warms up, or without the counters", () => {
    expect(counterReasons(vars({ resource_url_domain_rejections: 0 }), T)).toEqual([]);
    expect(counterReasons({ process_start_ms: T - 60_000, resource_url_domain_rejections: 9 }, T)).toEqual([]);
    expect(counterReasons(null, T)).toEqual([]);
  });

  it("builds a copyable check command, quoted for a shell", () => {
    expect(checkCommand("https://www.example.test/a.css?x=1&y=2")).toBe("curl -sI 'https://www.example.test/a.css?x=1&y=2'");
    expect(checkCommand("https://www.example.test/it's.png")).toBe("curl -sI 'https://www.example.test/it'\\''s.png'");
    expect(checkCommand("http://[2001:db8::1]/a.png")).toBe("curl -gsI 'http://[2001:db8::1]/a.png'");
    expect(CHECK_READ).toMatch(/Cache-Control/);
  });
});

describe("what a client gets", () => {
  const rows = (alternates: Record<string, unknown>[]) => toVariantRows({ alternates });
  const v = (over: Record<string, unknown>) => ({ is_sentinel: false, content_type: "image", hit_count: 1, ...over });
  it("says by accepted format what a client gets, never one size for a format with several variants", () => {
    const hero = rows([
      v({ format: "original", size: 45056 }),
      v({ format: "webp", size: 30720, hit_count: 9, viewport: "desktop", density: "1x" }),
      v({ format: "webp", size: 20000, hit_count: 1, viewport: "mobile", density: "2x+" }),
      v({ format: "avif", size: 21504, viewport: "mobile", density: "2x+", save_data: true }),
    ]);
    expect(clientSentence(hero)).toBe(
      "Mobile browsers on high-density screens with data saver that accept AVIF get 21.0 KB. " +
        "Browsers that accept WebP get 19.5 KB to 30.0 KB, depending on the device. The original is 44.0 KB.",
    );
    // One variant for every client: no class to name.
    expect(clientSentence(rows([v({ format: "webp", size: 30720, original_size: 45056 })]))).toBe(
      "Browsers that accept WebP get 30.0 KB. The original is 44.0 KB.",
    );
    expect(clientSentence(rows([v({ format: "webp", size: 30720, viewport: "desktop", density: "1x" })]))).toBe(
      "Desktop browsers on standard-density screens without data saver that accept WebP get 30.0 KB.",
    );
    // A range names what all its variants share: two mobile WebP variants are for mobile browsers only.
    expect(
      clientSentence(
        rows([
          v({ format: "webp", size: 30720, viewport: "mobile", density: "1x" }),
          v({ format: "webp", size: 20000, viewport: "mobile", density: "2x+" }),
        ]),
      ),
    ).toBe("Mobile browsers without data saver that accept WebP get 19.5 KB to 30.0 KB, depending on the device.");
    // Mixed data saver: neither with nor without is named.
    expect(
      clientSentence(
        rows([
          v({ format: "avif", size: 30720, viewport: "mobile" }),
          v({ format: "avif", size: 20000, viewport: "mobile", save_data: true }),
        ]),
      ),
    ).toBe("Mobile browsers that accept AVIF get 19.5 KB to 30.0 KB, depending on the device.");
    expect(clientSentence(rows([v({ format: "original", size: 1 })]))).toBeNull();
    expect(clientSentence([])).toBeNull();
  });
  it("asks as the chosen client; a blank custom User-Agent sends none", () => {
    expect(lookupUserAgent("desktop", "")).toMatch(/Windows NT/);
    expect(lookupUserAgent("phone", "")).toMatch(/Mobile/);
    expect(lookupUserAgent("custom", "  ExampleBot/1.0 ")).toBe("ExampleBot/1.0");
    expect(lookupUserAgent("custom", " ")).toBeUndefined();
  });
});

describe("a page that looks wrong", () => {
  it("is a page when stored as HTML or without a file extension", () => {
    expect(isPageUrl("https://www.example.test/")).toBe(true);
    expect(isPageUrl("https://www.example.test/blog/post?x=1")).toBe(true);
    expect(isPageUrl("https://www.example.test/a.css")).toBe(false);
    expect(isPageUrl("https://www.example.test/hero.png?v=2")).toBe(false);
    const html = toVariantRows({ alternates: [{ is_sentinel: false, format: "original", content_type: "html" }] });
    expect(isPageUrl("https://www.example.test/index.html", html)).toBe(true);
    expect(isPageUrl("not a url")).toBe(false);
  });

  it("adds its parameter with ? or &, after an existing query string", () => {
    expect(withQueryParameter("https://www.example.test/p", "PageSpeed=off")).toBe("https://www.example.test/p?PageSpeed=off");
    expect(withQueryParameter("https://www.example.test/p?a=1", "PageSpeed=off")).toBe("https://www.example.test/p?a=1&PageSpeed=off");
    expect(withQueryParameter("https://www.example.test/p?", "PageSpeed=off")).toBe("https://www.example.test/p?PageSpeed=off");
    expect(pageCheckLinks("https://www.example.test/p?a=1")).toEqual({
      off: "https://www.example.test/p?a=1&PageSpeed=off",
      oneFilterOff: "https://www.example.test/p?a=1&PageSpeedFilters=-{filter}",
    });
  });

  it("keeps the fix in each web server's form", () => {
    const fix = pageFixSnippets("https://www.example.test/p");
    expect(fix.nginx).toBe('pagespeed DisableFilters {filter};\npagespeed Disallow "https://www.example.test/p";');
    expect(fix.apache).toBe('ModPagespeedDisableFilters {filter}\nModPagespeedDisallow "https://www.example.test/p"');
    expect(fix.iis).toMatch(/^pagespeed DisableFilters \{filter\}\n/);
  });
});

describe("the way back", () => {
  it("returns to the page the reader came from, with its view", () => {
    expect(wayBack("#/urls?offset=50&q=hero", true)).toEqual({ href: "#/urls?offset=50&q=hero", label: "URLs" });
    expect(wayBack("#/logs?source=module&level=debug&q=x", false)).toEqual({ href: "#/logs?source=module&level=debug&q=x", label: "Logs" });
    expect(wayBack("#/overview", false)).toEqual({ href: "#/overview", label: "Overview" });
    expect(wayBack("#/optimizer", true)).toEqual({ href: "#/optimizer", label: "Optimizer status" });
  });

  it("opened directly, from another URL's page or an unknown address: the page it lives under on this console", () => {
    for (const previous of ["", "#/urls/detail?url=%2Fa&host=a.test&scheme=https", "#/nowhere"]) {
      expect(wayBack(previous, true)).toEqual({ href: "#/urls", label: "URLs" });
      expect(wayBack(previous, false)).toEqual({ href: "#/overview", label: "Overview" });
    }
  });
});

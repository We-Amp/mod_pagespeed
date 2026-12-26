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
  countersNote,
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
  hostConsoleHref,
  lookupIsFinal,
  lookupRefused,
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
// A stylesheet's record in the shape the optimizer lists it: every copy carries
// the worker's flag; the uncompressed copy is 1,000 bytes under the origin's size.
const CSS_RECORD: Record<string, unknown>[] = [{"alternate_id": 136, "content_type": "css", "encoding": "brotli", "flags": 2, "format": "original", "hit_count": 7, "is_sentinel": false, "original_size": 120000, "size": 18000, "viewport": "desktop", "density": "1x"}, {"alternate_id": 72, "content_type": "css", "encoding": "gzip", "flags": 2, "format": "original", "hit_count": 3, "is_sentinel": false, "original_size": 120000, "size": 20000, "viewport": "desktop", "density": "1x"}, {"alternate_id": 8, "content_type": "css", "encoding": "identity", "flags": 2, "format": "original", "hit_count": 4, "is_sentinel": false, "original_size": 120000, "size": 119000, "viewport": "desktop", "density": "1x"}, {"alternate_id": 80, "content_type": "css", "encoding": "gzip", "flags": 2, "format": "original", "hit_count": 2, "is_sentinel": false, "original_size": 119000, "size": 20000, "viewport": "mobile", "density": "2x+"}, {"alternate_id": 144, "content_type": "css", "encoding": "brotli", "flags": 2, "format": "original", "hit_count": 2, "is_sentinel": false, "original_size": 119000, "size": 18000, "viewport": "mobile", "density": "2x+"}, {"alternate_id": 88, "content_type": "css", "encoding": "gzip", "flags": 2, "format": "original", "hit_count": 2, "is_sentinel": false, "original_size": 119000, "size": 20000, "viewport": "desktop", "density": "2x+"}, {"alternate_id": 152, "content_type": "css", "encoding": "brotli", "flags": 2, "format": "original", "hit_count": 2, "is_sentinel": false, "original_size": 119000, "size": 18000, "viewport": "desktop", "density": "2x+"}, {"alternate_id": 12, "hit_count": 9, "is_sentinel": true, "size": 120200}];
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

  it("a host name with a path is taken as https", () => {
    const target = inspectTarget(" www.example.test/img/hero.png?v=2 ");
    expect(target.ok && target.key).toEqual(KEY);
    const port = inspectTarget("Example.test:8443/");
    expect(port.ok && port.key).toEqual({ url: "/", host: "example.test", scheme: "https" });
  });

  it("anything without a host is refused with an example, never guessed", () => {
    expect(INSPECT_INPUT_HELP).toBe("Enter a URL with its host, for example https://www.example.com/page.");
    for (const text of ["", "   ", "/img/hero.png", "hero.png", "img/hero.png", "www.example.test", "javascript:alert(1)//a.test/x", "a b.test/x", "ftp://example.test/a", "javascript:alert(1)", "https://"]) {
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
    const kinds = ["current", "not-current", "original-url", "other-host", "other-settings", "only-site", "host-not-configured", "site-not-active", "no-answer"];
    expect(kinds.filter((k) => lookupIsFinal(k as never))).toEqual(["original-url", "other-host", "host-not-configured", "site-not-active"]);
  });

  it("nothing found with another host's settings is no answer about the URL", () => {
    const at = (over: object, value: string, site?: string) =>
      moduleLookup(fulfilled<CacheEntryResponse>({ url: "", value, ...(site === undefined ? {} : { site }) }), {
        isGlobal: true,
        consoleHost: "www.example.test",
        urlHost: "demo.example.test",
        ...over,
      }).kind;
    expect(at({}, dump(false))).toBe("other-settings");
    // Found is found, whatever settings found it.
    expect(at({}, dump(true))).toBe("current");
    // The console's own host, or a per-host console: those are the URL's settings.
    expect(at({ urlHost: "WWW.example.test" }, dump(false))).toBe("not-current");
    expect(at({ isGlobal: false }, dump(false))).toBe("not-current");
    // A module that names the site it answered for.
    expect(at({}, dump(false), "demo.example.test")).toBe("not-current");
    // An empty name is the only site the module knows, whatever the URL's host.
    expect(at({}, dump(false), "")).toBe("only-site");
    expect(at({}, dump(true), "")).toBe("current");
    expect(at({ urlHost: "www.example.test" }, dump(false), "")).toBe("not-current");
  });

  it("a host the module has no site for, or is off for, is an answer and no failed read", () => {
    const refused = (reason?: string) => moduleLookup(rejected(new ApiError(404, "sentence", reason))).kind;
    expect(refused("host_not_configured")).toBe("host-not-configured");
    expect(refused("site_not_active")).toBe("site-not-active");
    expect(refused()).toBe("no-answer");
    expect(lookupRefused("host-not-configured")).toBe(true);
    expect(lookupRefused("no-answer")).toBe(false);
  });

  it("the URL's page on its host's console, only where that console's address is known", () => {
    const here = { protocol: "https:", port: "" };
    const detail = "#/urls/detail?url=%2Fimg%2Fhero.png%3Fv%3D2&host=www.example.test&scheme=https";
    expect(hostConsoleHref("/pagespeed_global_admin", KEY, here)).toBe(`https://www.example.test/pagespeed_admin/${detail}`);
    // A server on another port has its sites there; another scheme has another port.
    expect(hostConsoleHref("/pagespeed_global_admin", KEY, { ...here, port: "8443" })).toBe(`https://www.example.test:8443/pagespeed_admin/${detail}`);
    expect(hostConsoleHref("/pagespeed_global_admin", KEY, { protocol: "http:", port: "8080" })).toBe(`https://www.example.test/pagespeed_admin/${detail}`);
    // Renamed path, or nothing an address can hold.
    expect(hostConsoleHref("/my-console", KEY, here)).toBeNull();
    expect(hostConsoleHref("/pagespeed_global_admin", { ...KEY, scheme: "javascript" as never }, here)).toBeNull();
    expect(hostConsoleHref("/pagespeed_global_admin", { ...KEY, host: "a.test/x?" }, here)).toBeNull();
    expect(hostConsoleHref("/pagespeed_global_admin", { ...KEY, host: "me@a.test" }, here)).toBeNull();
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
      "Stored compressed.": "stored-compressed",
      "Being optimized now.": "processing",
      "On hold.": "on-hold",
      "Being rechecked.": "rechecking",
      "Stored, not smaller.": "kept",
      "Stored page.": "stored-page",
      "No stored page.": "no-stored-page",
      "No record returned.": "no-record-returned",
      "No record found.": "no-record-found",
      "No record.": "no-record",
      "Not optimized.": "not-optimized",
      "Still looking.": "still-looking",
      "On the whole-server console.": "whole-server",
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
    // Minified by the worker (the uncompressed copy is smaller), then compressed: optimized.
    const css = record([
      variant({ content_type: "css", size: 8000, original_size: 9000, flags: 2 }),
      variant({ content_type: "css", encoding: "brotli", size: 2000, original_size: 9000, hit_count: 5, flags: 2 }),
    ]);
    expect(line({ record: css })[1]).toBe(
      "Optimized. Rewritten 11.1% smaller before compression. Browsers that accept brotli get 1.95 KB instead of 8.79 KB, 77.8% smaller.",
    );
    expect(line({ record: record([variant({ format: "avif" }), variant({ format: "webp" })]) })[1]).toBe("Optimized.");
  });

  it("compressed copies of an unchanged file are stored compressed, not optimized, whatever the worker's flag says", () => {
    // The worker sets its flag on every copy it writes, the compressed copies
    // of a file it found already minimal included: sizes decide.
    const css = record([
      variant({ content_type: "css", size: 116_000, original_size: 116_000, flags: 2 }),
      variant({ content_type: "css", encoding: "brotli", size: 18_600, original_size: 116_000, hit_count: 50, flags: 2 }),
      variant({ content_type: "css", encoding: "gzip", size: 22_000, original_size: 116_000, hit_count: 5, flags: 2 }),
    ]);
    expect(line({ record: css })).toEqual([
      "stored-compressed",
      "Stored compressed. Not rewritten. Sent as brotli: 18.2 KB instead of 113 KB uncompressed.",
    ]);
    expect(urlVerdict(input({ record: css })).level).toBe("info");
    // Without sizes nothing is said about rewriting.
    expect(line({ record: record([variant({ encoding: "gzip", content_type: "css", flags: 2 })]) })[1]).toBe("Stored compressed.");
  });

  it("a stylesheet record: rewritten by under 1%, then sent compressed", () => {
    expect(line({ record: record(CSS_RECORD) })).toEqual([
      "optimized",
      "Optimized. Rewritten 0.8% smaller before compression. The most-served brotli copy is 17.6 KB instead of 117 KB, 85.0% smaller.",
    ]);
    // The same record had the worker found the file minimal: every copy made from the origin's own bytes.
    const unchanged = CSS_RECORD.map((a) => ({ ...a, original_size: 120_000, size: a.encoding === "identity" ? 120_000 : a.size }));
    expect(line({ record: record(unchanged) })).toEqual([
      "stored-compressed",
      "Stored compressed. Not rewritten. Sent as brotli: 17.6 KB instead of 117 KB uncompressed.",
    ]);
  });

  it("an image re-encoded in its own format is optimized, never stored compressed", () => {
    const jpeg = record([variant({ content_type: "image", size: 30_000, original_size: 45_000, flags: 2, hit_count: 3 })]);
    expect(line({ record: jpeg })[0]).toBe("optimized");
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
      "No record returned. The URL index lists this URL, but no record came back for it this time. The page asks again every 30 seconds, and Refresh asks now.",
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
    // A busy index: nothing is concluded from the miss under the address as given.
    expect(line({ notInIndex: true, siteCheck: "checking" })).toEqual([
      "still-looking",
      "Still looking. No record under the address as given. The URL index is busy; the page asks it again in a few seconds for the site this server may keep the URL under.",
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

  it("a lookup that says nothing about this URL gives no verdict, and the way to the console that can", () => {
    const place = { isGlobal: true, consoleHost: "a.test", urlHost: "b.test" };
    const elsewhere = moduleLookup(fulfilled<CacheEntryResponse>({ url: "", value: "cache_ok:false\n" }), place);
    const missing = moduleLookup(rejected(new ApiError(404, "x", "host_not_configured")));
    const off = moduleLookup(rejected(new ApiError(404, "x", "site_not_active")));
    for (const over of [{ notInIndex: true }, { notInIndex: true, siteCheck: "unresolved" as const }, { access: "none" as const }]) {
      for (const lookup of [elsewhere, missing]) {
        const v = urlVerdict(input({ ...over, lookup }));
        // Only the host this server is known to answer for gets a link: the other name comes from the address alone.
        expect([v.word, v.hostLink, v.reasons], JSON.stringify(over)).toEqual(["Unknown.", lookup === elsewhere, false]);
        if (lookup === missing) expect(v.text).toMatch(/If a wildcard or default site serves this name, open that host's own console\.$/);
        expect(v.text).not.toMatch(/spelling/);
      }
      expect(line({ ...over, lookup: off })).toEqual(["not-optimized", "Not optimized. The module is turned off for this host."]);
    }
    // A module that answers for every host from its only site says nothing about the name: no link.
    const only = moduleLookup(fulfilled<CacheEntryResponse>({ url: "", value: "cache_ok:false\n", site: "" }), place);
    for (const over of [{ notInIndex: true }, { access: "none" as const }]) {
      const v = urlVerdict(input({ ...over, lookup: only }));
      expect([v.word, v.hostLink]).toEqual(["Unknown.", false]);
    }
    // What the optimizer holds is the answer all the same.
    const webp = record([variant({ format: "webp", size: 1, original_size: 2 })]);
    expect(line({ record: webp, lookup: elsewhere })[0]).toBe("optimized");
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

  // The HTML cache's own store, as the optimizer's index lists it: the page as this server sent
  // it and the headers record it is served with, plus the page's content hash.
  const NOW = 1_797_773_970_634;
  const STORED_PAGE = [
    { alternate_id: 60, hit_count: 0, is_sentinel: true, last_access: NOW - 90_000, sentinel_name: "content_hash", size: 32 },
    { alternate_id: 12, hit_count: 2, is_sentinel: true, last_access: NOW - 120_000, sentinel_name: "original_content", size: 102_400 },
    { alternate_id: 108, hit_count: 1, is_sentinel: true, last_access: NOW - 120_000, sentinel_name: "headers_sidecar", size: 110 },
  ];

  it("reads the HTML cache's own store of a page as a stored page, with its size and last read", () => {
    expect(line({ page: true, nowMs: NOW, record: record(STORED_PAGE) })).toEqual([
      "stored-page",
      "Stored page. The HTML cache holds this page, 100 KB, last read about 2 min ago.",
    ]);
    // With no hit, the record's time is when the page was stored, not a read.
    const unread = STORED_PAGE.map((a) => (a.sentinel_name === "original_content" ? { ...a, hit_count: 0 } : a));
    expect(line({ page: true, nowMs: NOW, record: record(unread) })[1]).toBe(
      "Stored page. The HTML cache holds this page, 100 KB, stored 2 min ago and not read since.",
    );
    // The URL's shape does not matter: the two records are the HTML cache's.
    expect(line({ nowMs: NOW, record: record(STORED_PAGE) })[0]).toBe("stored-page");
    const withMarkdown = [...STORED_PAGE, { is_sentinel: true, sentinel_name: "agent_markdown", size: 2000 }];
    expect(line({ page: true, nowMs: NOW, record: record(withMarkdown) })[1]).toBe(
      "Stored page. The HTML cache holds this page, 100 KB, last read about 2 min ago, and a Markdown copy for AI agents.",
    );
    expect(urlVerdict(input({ page: true, nowMs: NOW, record: record(STORED_PAGE) })).reasons).toBe(false);
  });

  it("an address without an extension holding the original alone: explained as a page only where there is an HTML cache, never asserted", () => {
    const bytesOnly = STORED_PAGE.filter((a) => a.sentinel_name !== "headers_sidecar");
    expect(line({ page: true, htmlCache: true, record: record(bytesOnly) })).toEqual([
      "kept",
      "Stored, not smaller. Only the original is stored. If this is an HTML page, the HTML cache does not answer from it: its headers record is missing.",
    ]);
    expect(urlVerdict(input({ page: true, htmlCache: true, record: record(bytesOnly) })).reasons).toBe(false);
    // No HTML cache on this server: the original alone is a file's, with the file verdict.
    expect(line({ page: true, htmlCache: false, record: record(bytesOnly) })).toEqual([
      "kept",
      "Stored, not smaller. The optimizer holds no smaller copy of it.",
    ]);
    // Records of a page but no page at all.
    expect(line({ page: true, record: record([STORED_PAGE[0]]) })[1]).toBe(
      "No stored page. The optimizer holds records for this URL but not the page itself, so the HTML cache does not answer for it.",
    );
    // A file with the same records keeps the file verdict.
    expect(line({ record: record(bytesOnly) })[0]).toBe("kept");
  });

  it("the state table: every input lands on one of the eleven states or unknown, never on 'not optimized yet'", () => {
    const table: Array<[Parameters<typeof input>[0], string]> = [
      [{ record: record([variant({ format: "webp", size: 1, original_size: 2 })]) }, "Optimized."],
      [{ cooldown: { reason: "processing" } }, "Being optimized now."],
      [{ notInIndex: true, cooldown: { reason: "processing" } }, "Being optimized now."],
      [{ cooldown: { reason: "write_failure" } }, "On hold."],
      [{ cooldown: { reason: "revalidation" } }, "Being rechecked."],
      [{ record: record([variant({ size: 2, original_size: 2 })]) }, "Stored, not smaller."],
      [{ record: record([variant({ content_type: "html" })]) }, "Stored page."],
      [{ page: true, record: record([{ is_sentinel: true, sentinel_name: "content_hash" }]) }, "No stored page."],
      [{ notInIndex: true, listed: true }, "No record returned."],
      [{ notInIndex: true, siteCheck: "unresolved" }, "No record found."],
      [{ notInIndex: true }, "No record."],
      [{ access: "unreadable" }, "Unknown."],
      [{ access: "not-answering" }, "Unknown."],
    ];
    for (const [over, word] of table) expect(urlVerdict(input(over)).word, JSON.stringify(over)).toBe(word);
    expect(new Set(table.map(([, w]) => w)).size).toBe(11);
  });

  it("the usual reasons follow only with evidence the URL was seen and kept", () => {
    expect(urlVerdict(input({ record: record([variant({ size: 2, original_size: 2 })]) })).reasons).toBe(true);
    expect(urlVerdict(input({ cooldown: { reason: "made_up" } })).reasons).toBe(true);
    for (const over of [{ notInIndex: true }, { notInIndex: true, siteCheck: "unresolved" as const }, { access: "unreadable" as const }])
      expect(urlVerdict(input(over)).reasons, JSON.stringify(over)).toBe(false);
  });

  it("unknown always says why: the record out of reach here, or what the module could not say", () => {
    // A per-host console leads with what the module said, never "Unknown.".
    expect(line({ access: "not-here", lookup: NOT_CURRENT })).toEqual([
      "whole-server",
      "On the whole-server console. The module has no up-to-date rewritten copy of this URL. The optimizer's record of it, and any copy it stored, is listed there, not on this host's console.",
    ]);
    expect(line({ access: "not-here", lookup: ORIGINAL })[1]).toBe(
      "On the whole-server console. The module's lookup answers only for rewritten URLs. The optimizer's record of it, and any copy it stored, is listed there, not on this host's console.",
    );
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
    expect(said({ rows: page })["optimized-files"]).toBe("Not applicable: the HTML cache stores a page as this server sent it.");
    // The HTML cache's own store of a page: its bytes and its headers record.
    const NOW = 1_797_773_970_634;
    const stored = rows([
      { alternate_id: 12, is_sentinel: true, sentinel_name: "original_content", size: 102_400, last_access: NOW - 120_000 },
      { alternate_id: 108, is_sentinel: true, sentinel_name: "headers_sidecar", size: 110, last_access: NOW - 120_000 },
    ]);
    const calculator = { url: "https://www.example.test/calculator/", nowMs: NOW };
    expect(said({ ...calculator, rows: stored })).toMatchObject({
      "stored-page": "Found. The HTML cache holds this page, 100 KB, stored 2 min ago and not read since.",
      "optimized-files": "Not applicable: the HTML cache stores a page as this server sent it.",
    });
    expect(said({ ...calculator, htmlCache: true, rows: stored.slice(0, 1) })["stored-page"]).toBe(
      "Not found. Only the original is stored. If this is an HTML page, the HTML cache does not answer from it: its headers record is missing.",
    );
    expect(said({ ...calculator, htmlCache: true, rows: stored.slice(0, 1) })["optimized-files"]).toBe("Not found. Only the original is stored.");
    // Without an HTML cache, nothing is said of a page.
    expect(said({ ...calculator, htmlCache: false, rows: stored.slice(0, 1) })["stored-page"]).toBe("Not found.");
    // An optimized file at an address without an extension is a file, not a page.
    const avatar = rows([
      { is_sentinel: false, format: "original", content_type: "image", size: 45210, original_size: 45210 },
      { is_sentinel: false, format: "webp", content_type: "image", size: 30000, original_size: 45210 },
      { is_sentinel: false, format: "avif", content_type: "image", size: 28000, original_size: 45210 },
    ]);
    expect(isPageUrl("https://www.example.test/avatar/123", avatar)).toBe(false);
    expect(said({ url: "https://www.example.test/avatar/123", htmlCache: true, rows: avatar })).toMatchObject({
      "stored-page": "Not found.",
      "optimized-files": "Found. 2 optimized copies (WebP, AVIF).",
    });
    expect(said({ rows: rows([{ is_sentinel: true, sentinel_name: "original_content", size: 1 }]) })["optimized-files"]).toBe(
      "Not found. Only the original is stored.",
    );
    // Compressed copies of the unchanged file are encodings, not optimized copies.
    const compressed = rows([
      { is_sentinel: false, format: "original", encoding: "brotli", content_type: "css", size: 100, original_size: 900 },
      { is_sentinel: false, format: "original", encoding: "gzip", content_type: "css", size: 120, original_size: 900 },
    ]);
    expect(said({ rows: compressed })["optimized-files"]).toMatch(/^Found\. 2 stored encodings \(.+\)\.$/);
    // A rewritten stylesheet's copies are optimized copies (the real record above, flags and all).
    expect(said({ rows: rows(CSS_RECORD) })["optimized-files"]).toMatch(/^Found\. 7 optimized copies/);
    // The list names every kind of copy counted: the uncompressed one too.
    expect(said({ rows: rows(CSS_RECORD) })["optimized-files"]).toBe("Found. 7 optimized copies (brotli, gzip, uncompressed).");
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

  it("does not repeat the verdict's reason in the rows", () => {
    const missing = moduleLookup(rejected(new ApiError(404, "x", "host_not_configured")));
    expect(said({ url: REWRITTEN, lookup: missing, verdictText: ` ${missing.text}` })).toMatchObject({
      "rewrite-result": "Not readable from this console.",
      "rewritten-file": "Not readable from this console.",
    });
  });

  it("gives the reason in the rows when the verdict is about something else", () => {
    const place = { isGlobal: true, consoleHost: "a.test", urlHost: "b.test" };
    const missed = (site?: string) => moduleLookup(fulfilled<CacheEntryResponse>({ url: "", value: "cache_ok:false\n", ...(site === undefined ? {} : { site }) }), place);
    const verdictText = " The optimizer holds 2 smaller copies of it.";
    for (const id of ["rewrite-result", "rewritten-file"]) {
      expect(said({ url: REWRITTEN, lookup: missed(), verdictText })[id]).toMatch(/^Not readable from this console\. This console looked it up with /);
      expect(said({ url: REWRITTEN, lookup: missed(""), verdictText })[id]).toMatch(/^Unknown\. The module found nothing in the only site /);
      expect(said({ url: REWRITTEN, lookup: missed(), verdictText: ` ${missed().text}` })[id]).toBe("Not readable from this console.");
    }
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
    expect(rows.every((r) => r.fix.length > 0)).toBe(true);
  });

  it("advises more image capacity only past the load threshold the other pages use", () => {
    const one = counterReasons(vars({ image_rewrites_dropped_due_to_load: 1, image_rewrites: 17 }), T);
    expect(one.map((r) => r.fix)).toEqual(["No change needed (17 rewritten): more capacity is worth it from 10 skipped and 5% of image work."]);
    const many = counterReasons(vars({ image_rewrites_dropped_due_to_load: 40, image_rewrites: 200 }), T);
    expect(many[0].fix).toBe("Raise ImageMaxRewritesAtOnce if the server has spare CPU, or add capacity.");
  });

  it("is empty with no counter above zero, while the server warms up, or without the counters", () => {
    expect(counterReasons(vars({ resource_url_domain_rejections: 0 }), T)).toEqual([]);
    expect(counterReasons({ process_start_ms: T - 60_000, resource_url_domain_rejections: 9 }, T)).toEqual([]);
    expect(counterReasons(null, T)).toEqual([]);
  });

  it("says whose counts they are, and leaves it out until that is known", () => {
    expect(countersNote(true)).toBe("These are whole-server counts, not a verdict on this URL.");
    expect(countersNote(false)).toBe("These are this host's counts, not a verdict on this URL.");
    expect(countersNote(null)).toBe("These counts are not a verdict on this URL.");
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

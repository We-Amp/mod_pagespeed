// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.

import { describe, expect, it } from "vitest";
import { ApiError } from "$lib/api/client";
import type { DaemonCooldownEntry } from "$lib/api/types";
import {
  DEFAULT_URL_SORT,
  buildUrlRows,
  detailHref,
  displayUrl,
  entryKey,
  entryKeyFromAbsoluteUrl,
  globalConsoleHref,
  globalConsoleUrlsHref,
  isFromIndex,
  isValidEntryPath,
  nextUrlSortState,
  urlSortChoices,
  urlSortChoiceValue,
  indexTotal,
  pageStart,
  pageWindow,
  parseDetailKey,
  readWholeIndex,
  urlsViewFromParams,
  urlsViewParams,
} from "./urls-api";

// The daemon's shape: `url` is the recorded path + query, never absolute.
const URLS_BODY = {
  urls: [
    { url: "/", hostname: "www.example.test", scheme: "https", alternate_count: 3 },
    { url: "/hero.png", hostname: "www.example.test", scheme: "https", alternate_count: 2 },
    { url: "/app.js?v=2", hostname: "cdn.example.test", scheme: "http", alternate_count: 0 },
  ],
  offset: 0,
  limit: 50,
  next_offset: 3,
  has_more: false,
  total: 3,
};

const COOLDOWNS: DaemonCooldownEntry[] = [
  { url: "/hero.png", hostname: "www.example.test", scheme: "https", reason: "processing", remaining_seconds: 42 },
  // Same path, another host: must NOT match the hero row.
  { url: "/", hostname: "other.example.test", scheme: "https", reason: "write_failure" },
];

const HERO = { url: "/hero.png", host: "www.example.test", scheme: "https" } as const;

describe("isValidEntryPath (the module's url rule)", () => {
  it("accepts recorded paths with a query", () => {
    for (const ok of ["/", "/hero.png", "/a%20b.png?x=1&y=2", "/a%25zz", "/a+b"]) {
      expect(isValidEntryPath(ok), ok).toBe(true);
    }
  });
  it("rejects absolute URLs, relative paths, spaces, controls, non-ASCII, fragments", () => {
    for (const bad of [
      "", "hero.png", "https://www.example.test/hero.png", "/a b", "/a\u0000",
      "/a\u007f", "/café", "/a#f", `/${"a".repeat(2048)}`,
    ]) {
      expect(isValidEntryPath(bad), JSON.stringify(bad)).toBe(false);
    }
    expect(isValidEntryPath(`/${"a".repeat(2047)}`)).toBe(true);
  });
});

describe("entryKey", () => {
  it("builds a key from valid parts only", () => {
    expect(entryKey("/hero.png", "www.example.test", "https")).toEqual(HERO);
    expect(entryKey("/hero.png", "[::1]", "http")).toEqual({ url: "/hero.png", host: "[::1]", scheme: "http" });
    expect(entryKey("/hero.png", "", "https")).toBeNull();
    expect(entryKey("/hero.png", "bad host", "https")).toBeNull();
    expect(entryKey("/hero.png", "www.example.test", "ftp")).toBeNull();
    expect(entryKey(7, "www.example.test", "https")).toBeNull();
  });
});

describe("detailHref / parseDetailKey", () => {
  it("round-trips path + query, host and scheme through the hash query", () => {
    const key = { url: "/a%20b.png?x=1&y=2", host: "www.example.test", scheme: "https" } as const;
    const href = detailHref(key);
    expect(href.startsWith("#/urls/detail?")).toBe(true);
    const params = new URLSearchParams(href.split("?").slice(1).join("?"));
    expect(parseDetailKey(params)).toEqual(key);
  });
  it("marks a link from the index's own row, and only that link", () => {
    const key = { url: "/hero.png", host: "www.example.test", scheme: "https", site: "0123456789abcdef".repeat(4) } as const;
    const listed = new URLSearchParams(detailHref(key, { fromIndex: true }).split("?")[1]);
    expect(isFromIndex(listed)).toBe(true);
    expect(parseDetailKey(listed)).toEqual(key);
    expect(isFromIndex(new URLSearchParams(detailHref(key).split("?")[1]))).toBe(false);
    expect(isFromIndex(new URLSearchParams("from=elsewhere"))).toBe(false);
  });
  it("rejects a missing part, an absolute url, or bad values", () => {
    expect(parseDetailKey(new URLSearchParams())).toBeNull();
    expect(parseDetailKey(new URLSearchParams("url=%2Fhero.png&host=www.example.test"))).toBeNull();
    expect(parseDetailKey(new URLSearchParams("url=%2Fhero.png&scheme=https"))).toBeNull();
    expect(
      parseDetailKey(new URLSearchParams("url=https%3A%2F%2Fx.test%2Fa&host=x.test&scheme=https")),
    ).toBeNull();
    expect(parseDetailKey(new URLSearchParams("url=%2Fa%23b&host=x.test&scheme=https"))).toBeNull();
    expect(parseDetailKey(new URLSearchParams("url=%2Fa&host=x.test&scheme=ftp"))).toBeNull();
  });
});

const SITE = "0123456789abcdef".repeat(4);

describe("site on an entry key", () => {
  it("keeps a valid 64-hex site from a list entry on the row key", () => {
    const rows = buildUrlRows(
      { urls: [{ url: "/hero.png", hostname: "www.example.test", scheme: "https", site: SITE }] },
      [],
      "",
      DEFAULT_URL_SORT,
    );
    expect(rows[0].key).toEqual({ url: "/hero.png", host: "www.example.test", scheme: "https", site: SITE });
  });
  it("drops a malformed site and leaves the key unsited", () => {
    for (const site of ["", "ABCDEF".repeat(11).slice(0, 64), SITE.slice(1), `${SITE}0`, 7, null]) {
      expect(entryKey("/a", "x.test", "https", site)).toEqual({ url: "/a", host: "x.test", scheme: "https" });
    }
  });
  it("round-trips through the detail route", () => {
    const key = { url: "/hero.png", host: "www.example.test", scheme: "https", site: SITE } as const;
    const href = detailHref(key);
    expect(href).toContain(`site=${SITE}`);
    expect(parseDetailKey(new URLSearchParams(href.split("?").slice(1).join("?")))).toEqual(key);
  });
  it("omits site from the route for an unsited key", () => {
    const key = { url: "/hero.png", host: "www.example.test", scheme: "https" } as const;
    expect(detailHref(key)).not.toContain("site=");
  });
  it("leaves a pasted URL unsited", () => {
    expect(entryKeyFromAbsoluteUrl("https://www.example.test/hero.png")).not.toHaveProperty("site");
  });
});

describe("entryKeyFromAbsoluteUrl", () => {
  it("splits a full URL into path + query, host and scheme", () => {
    expect(entryKeyFromAbsoluteUrl("https://www.example.test/hero.png?v=2")).toEqual({
      url: "/hero.png?v=2",
      host: "www.example.test",
      scheme: "https",
    });
    // The URL API canonicalizes like the module does: lowercase host, no
    // port, percent-encoded path, "/" for an empty path.
    expect(entryKeyFromAbsoluteUrl("HTTP://WWW.Example.TEST:8080/a b.png")).toEqual({
      url: "/a%20b.png",
      host: "www.example.test",
      scheme: "http",
    });
    expect(entryKeyFromAbsoluteUrl("https://www.example.test")).toEqual({
      url: "/",
      host: "www.example.test",
      scheme: "https",
    });
  });
  it("is null for anything that is not an absolute http(s) URL", () => {
    expect(entryKeyFromAbsoluteUrl("/relative")).toBeNull();
    expect(entryKeyFromAbsoluteUrl("ftp://x.test/a")).toBeNull();
    expect(entryKeyFromAbsoluteUrl("not a url")).toBeNull();
  });
});

describe("displayUrl", () => {
  it("joins scheme, host and path + query", () => {
    expect(displayUrl(HERO)).toBe("https://www.example.test/hero.png");
  });
});

describe("globalConsoleUrlsHref", () => {
  it("maps the per-vhost admin path to the whole-server URLs page", () => {
    expect(globalConsoleUrlsHref("/pagespeed_admin")).toBe(
      "/pagespeed_global_admin/#/urls",
    );
  });
  it("is null on the global console itself and on a renamed admin path", () => {
    expect(globalConsoleUrlsHref("/pagespeed_global_admin")).toBeNull();
    expect(globalConsoleUrlsHref("/renamed_admin")).toBeNull();
  });
});

describe("globalConsoleHref", () => {
  it("maps any mount ending in the per-vhost admin path to the whole-server page", () => {
    expect(globalConsoleHref("/pagespeed_admin", "#/logs")).toBe("/pagespeed_global_admin/#/logs");
    expect(globalConsoleHref("/site/pagespeed_admin", "#/urls")).toBe("/site/pagespeed_global_admin/#/urls");
  });
  it("is null on the global console itself and on a renamed admin path", () => {
    expect(globalConsoleHref("/pagespeed_global_admin", "#/logs")).toBeNull();
    expect(globalConsoleHref("/renamed_admin", "#/logs")).toBeNull();
  });
  it("is null for a path that would not stay on this host", () => {
    for (const base of [
      "//other.test/pagespeed_admin",
      "///other.test/pagespeed_admin",
      "/\\other.test/pagespeed_admin",
      "\\\\other.test/pagespeed_admin",
      "javascript:x/pagespeed_admin",
      "pagespeed_admin",
    ]) {
      expect(globalConsoleHref(base, "#/logs"), base).toBeNull();
      expect(globalConsoleUrlsHref(base), base).toBeNull();
    }
  });
  it("keeps a same-host path, whatever it holds after its first slash", () => {
    expect(globalConsoleHref("/a//b/pagespeed_admin", "")).toBe("/a//b/pagespeed_global_admin/");
    expect(globalConsoleHref("/%2F%2Fother.test/pagespeed_admin", "#/urls")).toBe("/%2F%2Fother.test/pagespeed_global_admin/#/urls");
    // An absolute address keeps its own host.
    expect(globalConsoleHref("https://site.test/pagespeed_admin", "")).toBe("https://site.test/pagespeed_global_admin/");
    // Every href built on a path stays on the page's host.
    const here = "https://site-a.test";
    for (const base of ["/pagespeed_admin", "/site/pagespeed_admin", "/a//b/pagespeed_admin"]) {
      expect(new URL(globalConsoleHref(base, "#/logs")!, here).origin).toBe(here);
    }
  });
});

describe("buildUrlRows", () => {
  it("maps entries to keys and joins cooldowns on the full key", () => {
    const rows = buildUrlRows(URLS_BODY, COOLDOWNS, "", DEFAULT_URL_SORT);
    expect(rows).toHaveLength(3);
    const hero = rows.find((r) => r.display === "https://www.example.test/hero.png");
    expect(hero?.key).toEqual(HERO);
    expect(hero?.variants).toBe(2);
    // The scheme and host part, shown apart from the path.
    expect(hero?.origin).toBe("https://www.example.test");
    expect(hero?.cooldown?.reason).toBe("processing");
    const home = rows.find((r) => r.display === "https://www.example.test/");
    expect(home?.cooldown).toBeNull(); // the "/" cooldown belongs to another host
    expect(rows.find((r) => r.host === "cdn.example.test")?.display).toBe(
      "http://cdn.example.test/app.js?v=2",
    );
  });
  it("under a lens, only that host's rows, compared exactly", () => {
    const rows = buildUrlRows(URLS_BODY, COOLDOWNS, "", DEFAULT_URL_SORT, "www.example.test");
    expect(rows.map((r) => r.host)).toEqual(["www.example.test", "www.example.test"]);
    expect(buildUrlRows(URLS_BODY, COOLDOWNS, "", DEFAULT_URL_SORT, "example.test")).toEqual([]);
    expect(buildUrlRows(URLS_BODY, COOLDOWNS, "", DEFAULT_URL_SORT, null)).toHaveLength(3);
  });
  it("survives a garbage reply without NaN or undefined leaking", () => {
    const garbage = {
      urls: [
        null,
        42,
        {},
        { url: 7 },
        { url: "" },
        { url: "/ok.png", hostname: "ok.test", scheme: "https", alternate_count: "many" },
        { url: "/neg.png", hostname: "neg.test", scheme: "https", alternate_count: -2 },
        { url: "/nohost.png", scheme: "https", alternate_count: 1 },
      ],
      total: -3,
      has_more: "yes",
    };
    const rows = buildUrlRows(garbage as never, [], "", DEFAULT_URL_SORT);
    expect(rows.map((r) => r.display)).toEqual([
      "https:///nohost.png",
      "https://neg.test/neg.png",
      "https://ok.test/ok.png",
    ]);
    for (const row of rows) {
      expect(Number.isNaN(row.variants)).toBe(false);
      expect(row.variants).toBeGreaterThanOrEqual(0);
      expect(row.cooldown).toBeNull();
    }
    // A row without a usable host cannot be opened.
    expect(rows.find((r) => r.display.includes("nohost"))?.key).toBeNull();
    expect(indexTotal(garbage as never)).toBeNull(); // -3 is not a sane total
  });
  it("keys duplicate entries distinctly: the each-block keys can never collide", () => {
    const dup = { url: "/dup.png", hostname: "a.test", scheme: "https", alternate_count: 1 };
    // Two identical entries, and two unusable entries that render alike.
    const rows = buildUrlRows(
      { urls: [dup, dup, { url: "/x", hostname: "h.test", scheme: "gopher" }, { url: "/x", hostname: "h.test", scheme: "ftp" }] } as never,
      [],
      "",
      DEFAULT_URL_SORT,
    );
    expect(rows).toHaveLength(4);
    expect(new Set(rows.map((r) => r.rowKey)).size).toBe(4);
  });
  it("filters on the full URL and the host, case-insensitively", () => {
    expect(buildUrlRows(URLS_BODY, [], "HERO", DEFAULT_URL_SORT).map((r) => r.display)).toEqual([
      "https://www.example.test/hero.png",
    ]);
    expect(buildUrlRows(URLS_BODY, [], "cdn", DEFAULT_URL_SORT).map((r) => r.display)).toEqual([
      "http://cdn.example.test/app.js?v=2",
    ]);
  });
  it("sorts by url, host and variants; variant ties stay url-ordered", () => {
    const byHost = buildUrlRows(URLS_BODY, [], "", { key: "host", asc: true });
    expect(byHost[0].host).toBe("cdn.example.test");
    const byVariants = buildUrlRows(URLS_BODY, [], "", { key: "variants", asc: false });
    expect(byVariants.map((r) => r.variants)).toEqual([3, 2, 0]);
    const byVariantsAsc = buildUrlRows(URLS_BODY, [], "", { key: "variants", asc: true });
    expect(byVariantsAsc[0].display).toBe("http://cdn.example.test/app.js?v=2");
  });
});

describe("nextUrlSortState", () => {
  it("flips the direction on the active key, else starts natural", () => {
    // From the default (traffic) order, the first click on URL sorts it ascending.
    expect(nextUrlSortState(DEFAULT_URL_SORT, "url")).toEqual({ key: "url", asc: true });
    expect(nextUrlSortState({ key: "url", asc: true }, "url")).toEqual({ key: "url", asc: false });
    expect(nextUrlSortState(DEFAULT_URL_SORT, "host")).toEqual({ key: "host", asc: true });
    expect(nextUrlSortState(DEFAULT_URL_SORT, "variants")).toEqual({ key: "variants", asc: false });
  });
});

describe("pageWindow and pageStart", () => {
  it("describes a page of the list, and an empty list", () => {
    expect(pageWindow(0, 3)).toEqual({ from: 1, to: 3, total: 3, hasMore: false });
    expect(pageWindow(50, 120)).toEqual({ from: 51, to: 100, total: 120, hasMore: true });
    expect(pageWindow(100, 120)).toEqual({ from: 101, to: 120, total: 120, hasMore: false });
    expect(pageWindow(0, 0)).toEqual({ from: 0, to: 0, total: 0, hasMore: false });
  });
  it("starts a page on a page boundary, inside the list", () => {
    expect(pageStart(0, 120)).toBe(0);
    expect(pageStart(2, 120)).toBe(0);
    expect(pageStart(75, 120)).toBe(50);
    // Past the end (a shorter list after a filter or a refresh): the last page.
    expect(pageStart(500, 120)).toBe(100);
    expect(pageStart(500, 0)).toBe(0);
    expect(pageStart(-5, 10)).toBe(0);
  });
});

describe("readWholeIndex", () => {
  const entry = (i: number) => ({ url: `/${i}`, hostname: "a.test", scheme: "https" });
  /** An index of `n` rows that answers `pageSize` rows a read at most. */
  const index = (n: number, pageSize = 500) => {
    const calls: Array<[number, number]> = [];
    const read = async (offset: number, limit: number) => {
      calls.push([offset, limit]);
      const take = Math.min(limit, pageSize);
      const urls = Array.from({ length: Math.max(0, Math.min(take, n - offset)) }, (_, k) => entry(offset + k));
      return { urls, offset, limit, next_offset: offset + urls.length, has_more: offset + urls.length < n, total: n };
    };
    return { read, calls };
  };
  it("reads every page of the index, in the module's largest reads", async () => {
    const { read, calls } = index(1234);
    const whole = await readWholeIndex(read);
    expect(whole.urls).toHaveLength(1234);
    expect(whole.complete).toBe(true);
    expect(whole.has_more).toBe(false);
    expect(whole.total).toBe(1234);
    expect(calls).toEqual([[0, 500], [500, 500], [1000, 500]]);
  });
  it("follows next_offset when the optimizer answers fewer rows than asked", async () => {
    const { read, calls } = index(250, 100);
    const whole = await readWholeIndex(read);
    expect(whole.urls).toHaveLength(250);
    expect(calls.map((c) => c[0])).toEqual([0, 100, 200]);
  });
  it("stops at the cap and says the read is not complete", async () => {
    const { read, calls } = index(5000);
    const whole = await readWholeIndex(read);
    expect(whole.urls).toHaveLength(2000);
    expect(whole.complete).toBe(false);
    expect(whole.total).toBe(5000);
    expect(calls).toHaveLength(4);
  });
  it("ends on a read that adds nothing, or an offset that does not move", async () => {
    let n = 0;
    const stuck = async () => {
      n += 1;
      return { urls: n === 1 ? [entry(0)] : [], next_offset: 0, has_more: true, total: 9 };
    };
    const whole = await readWholeIndex(stuck);
    expect(whole.urls).toHaveLength(1);
    expect(n).toBe(1);
    expect(whole.complete).toBe(false);
    let m = 0;
    const empty = async () => {
      m += 1;
      return { urls: m === 1 ? [entry(0)] : [], has_more: true, total: 9 };
    };
    expect((await readWholeIndex(empty)).urls).toHaveLength(1);
    expect(m).toBe(2);
  });
  it("lists a row that shifted into the next read once, and stops on a read with nothing new", async () => {
    const pages = [
      { urls: [entry(0), entry(1)], next_offset: 2, has_more: true, total: 4 },
      { urls: [entry(1), entry(2)], next_offset: 4, has_more: true, total: 4 },
      { urls: [entry(2)], next_offset: 5, has_more: true, total: 4 },
    ];
    let i = 0;
    const whole = await readWholeIndex(async () => pages[i++]);
    expect(whole.urls!.map((u) => u.url)).toEqual(["/0", "/1", "/2"]);
    expect(whole.complete).toBe(false);
    expect(i).toBe(3);
  });
  it("a busy later read is asked once more; busy again, what was read is the answer, marked not complete", async () => {
    const busy = new ApiError(429, '{"error":"busy"}');
    const { read } = index(1500);
    let n = 0;
    const flaky = async (offset: number, limit: number) => {
      n += 1;
      if (n === 2) throw busy;
      return read(offset, limit);
    };
    const retried = await readWholeIndex(flaky, 2000, 500, 0);
    expect(retried.urls).toHaveLength(1500);
    expect(retried.complete).toBe(true);
    expect(n).toBe(4);
    let m = 0;
    const stuck = async (offset: number, limit: number) => {
      m += 1;
      if (m >= 2) throw busy;
      return read(offset, limit);
    };
    const partial = await readWholeIndex(stuck, 2000, 500, 0);
    expect(partial.urls).toHaveLength(500);
    expect(partial.complete).toBe(false);
    expect(partial.busy).toBe(true);
    expect(partial.total).toBe(1500);
    expect(m).toBe(3);
    // A busy first read is passed on, for the page's own retry.
    await expect(readWholeIndex(async () => { throw busy; }, 2000, 500, 0)).rejects.toBe(busy);
  });
  it("keeps duplicates within one read as they are", async () => {
    const whole = await readWholeIndex(async () => ({ urls: [entry(0), entry(0)], has_more: false }));
    expect(whole.urls).toHaveLength(2);
  });
  it("passes a first answer that is not a list on as it is", async () => {
    const whole = await readWholeIndex(async () => ({ urls: "nope", total: -3 }) as never);
    expect(whole.urls).toBe("nope");
    expect(whole.complete).toBe(true);
  });
});

describe("the list's view in the address", () => {
  it("round-trips page and filter; defaults stay out of the address", () => {
    const view = { offset: 50, q: "hero png" };
    const params = urlsViewParams(view);
    expect(params).toEqual({ offset: "50", q: "hero png" });
    expect(urlsViewFromParams(new URLSearchParams(params as Record<string, string>))).toEqual(view);
    expect(urlsViewParams(urlsViewFromParams(new URLSearchParams()))).toEqual({ offset: null, q: null });
  });

  it("a malformed offset is the first page", () => {
    for (const offset of ["-3", "x", ""]) expect(urlsViewFromParams(new URLSearchParams({ offset })).offset).toBe(0);
    expect(urlsViewFromParams(new URLSearchParams("offset=2.5")).offset).toBe(2);
  });
});

describe("the default order: the hosts the optimizer served most first", () => {
  const body = {
    urls: [
      { url: "/fixture-a", hostname: "lab.example.test", scheme: "https", alternate_count: 3 },
      { url: "/", hostname: "www.example.test", scheme: "https", alternate_count: 1 },
      { url: "/fixture-b", hostname: "lab.example.test", scheme: "https", alternate_count: 2 },
      { url: "/about", hostname: "www.example.test", scheme: "https", alternate_count: 1 },
    ],
  } as unknown as Parameters<typeof buildUrlRows>[0];
  it("orders by the hosts' serves, then by URL", () => {
    const serves = new Map([["www.example.test", 280], ["lab.example.test", 3]]);
    const rows = buildUrlRows(body, [], "", DEFAULT_URL_SORT, null, serves);
    expect(rows.map((r) => r.display)).toEqual([
      "https://www.example.test/",
      "https://www.example.test/about",
      "https://lab.example.test/fixture-a",
      "https://lab.example.test/fixture-b",
    ]);
  });
  it("without serves per host: by host, then URL", () => {
    const rows = buildUrlRows(body, [], "", DEFAULT_URL_SORT);
    expect(rows[0].host).toBe("lab.example.test");
  });
});

describe("the phone's Sort by control", () => {
  it("names every order the page can be in with one of its choices", () => {
    const states = [
      { key: "traffic", asc: true },
      { key: "traffic", asc: false },
      { key: "url", asc: true },
      { key: "url", asc: false },
      { key: "host", asc: true },
      { key: "host", asc: false },
      { key: "variants", asc: true },
      { key: "variants", asc: false },
    ] as const;
    for (const showHost of [true, false]) {
      for (const sort of states) {
        const values = urlSortChoices(showHost, sort).map((c) => c.value);
        expect(values, `${showHost} ${sort.key}:${sort.asc}`).toContain(urlSortChoiceValue(sort));
      }
    }
  });
  it("offers the host orders with the Host column only", () => {
    expect(urlSortChoices(false, { key: "url", asc: true }).map((c) => c.value)).not.toContain("host:asc");
    expect(urlSortChoices(true, { key: "url", asc: true }).map((c) => c.value)).toContain("host:desc");
  });
});

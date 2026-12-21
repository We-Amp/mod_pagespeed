// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.

// The Cache page: Summary, Purge, Storage. Self-contained (support/mock-admin.ts); run after build.sh.

import { expect, test, type Page } from "@playwright/test";
import * as F from "./support/fixtures";
import { mockAdmin, openConsole, type Leaf, type Responder } from "./support/mock-admin";

test.use({ locale: "en-US", timezoneId: "UTC" });

test.describe("Cache", () => {
  test("the views are a tablist operated with the arrow keys, and the address keeps the view", async ({ page }) => {
    await mockAdmin(page, "pagespeed_admin", { ...F.allReplies(), cache: F.CACHE_STRUCTURE_PURGE_ON });
    await openConsole(page, "pagespeed_admin", "#/caches");
    await expect(page.getByRole("heading", { level: 1 })).toHaveText("Cache");
    const tabs = page.getByRole("tablist", { name: "Cache views" }).getByRole("tab");
    await expect(tabs).toHaveText(["Summary", "Purge", "Storage"]);
    await expect(tabs.nth(0)).toHaveAttribute("aria-selected", "true");
    await tabs.nth(0).focus();
    await page.keyboard.press("ArrowRight");
    await expect(tabs.nth(1)).toBeFocused();
    await expect(tabs.nth(1)).toHaveAttribute("aria-selected", "true");
    await expect(page.getByRole("tabpanel", { name: "Purge" })).toBeVisible();
    await expect(page).toHaveURL(/#\/caches\?view=purge$/);
    await page.keyboard.press("End");
    await expect(tabs.nth(2)).toBeFocused();
    await expect(page).toHaveURL(/#\/caches\?view=storage$/);
    await page.keyboard.press("Home");
    await expect(tabs.nth(0)).toBeFocused();
    await expect(page).toHaveURL(/#\/caches$/);
    // The lookup moved to URL detail: no lookup view here.
    await expect(page.getByLabel("URL to look up")).toHaveCount(0);
  });

  test("?view=storage opens Storage, ?view=purge&url= opens Purge with the field filled", async ({ page }) => {
    await mockAdmin(page, "pagespeed_admin", { ...F.allReplies(), cache: F.CACHE_STRUCTURE_PURGE_ON });
    await openConsole(page, "pagespeed_admin", "#/caches?view=storage");
    await expect(page.getByRole("tab", { name: "Storage" })).toHaveAttribute("aria-selected", "true");
    await openConsole(page, "pagespeed_admin", "#/caches?view=purge&url=https%3A%2F%2Fsite-a.test%2Fa.css");
    await expect(page.getByRole("tab", { name: "Purge" })).toHaveAttribute("aria-selected", "true");
    await expect(page.getByLabel("URL to purge", { exact: true })).toHaveValue("https://site-a.test/a.css");
  });

  test("with purging off, Purge says how to turn it on and offers no purge", async ({ page }) => {
    await mockAdmin(page, "pagespeed_admin", { ...F.allReplies(), cache: F.CACHE_STRUCTURE });
    await openConsole(page, "pagespeed_admin", "#/caches?view=purge");
    const off = page.getByTestId("purge-disabled-note");
    await expect(off.locator("p").first()).toHaveText("Purging is off. Turn it on with EnableCachePurge on.");
    await expect(off.getByTestId("snippet-neutral")).toHaveText("EnableCachePurge on");
    await expect(page.getByText("Purging off", { exact: true })).toBeVisible();
    await expect(page.getByRole("button", { name: "Purge URL" })).toHaveCount(0);
  });

  test("with purging off on IIS, the line to paste is the IIS one", async ({ page }) => {
    await mockAdmin(page, "pagespeed_admin", {
      ...F.allReplies(),
      config: F.ok({ ...(F.CONFIG_VHOST.body as object), server_type: "iis" }),
      cache: F.CACHE_STRUCTURE,
    });
    await openConsole(page, "pagespeed_admin", "#/caches?view=purge");
    const off = page.getByTestId("purge-disabled-note");
    await expect(off.getByRole("tab", { name: "IIS" })).toHaveAttribute("aria-selected", "true");
    await expect(off.getByTestId("snippet-code")).toHaveText("pagespeed EnableCachePurge on");
    await expect(off.getByTestId("snippet-detected")).toHaveText("Reported by the server: IIS");
  });

  test("until purging is known to be on or off, Purge draws no form, and the tabs do not move when it is", async ({ page }) => {
    // Purging off, the cache listing slow: no purge control is ever drawn.
    await mockAdmin(page, "pagespeed_global_admin", { ...F.allReplies(), config: F.CONFIG_GLOBAL, cache: F.CACHE_STRUCTURE }, { delayMs: { cache: 1500 } });
    await openConsole(page, "pagespeed_global_admin", "#/caches?view=purge");
    const tabs = page.getByRole("tablist", { name: "Cache views" });
    await expect(page.getByTestId("purge-checking")).toHaveText("Checking whether purging is on…");
    const before = (await tabs.boundingBox())!.y;
    await expect(page.getByRole("button", { name: "Purge URL" })).toHaveCount(0);
    await expect(page.getByRole("button", { name: "Purge entire cache" })).toHaveCount(0);
    await expect(page.getByTestId("purge-reach")).toHaveCount(0);
    await expect(page.getByTestId("purge-state")).toHaveText("Purging off");
    await expect(page.getByTestId("purge-disabled-note")).toBeVisible();
    await expect(page.getByTestId("purge-checking")).toHaveCount(0);
    await expect(page.getByRole("button", { name: "Purge URL" })).toHaveCount(0);
    expect((await tabs.boundingBox())!.y).toBe(before);
  });

  test("the purging badge's place is kept from the start: opening Purge does not move the tabs", async ({ page }) => {
    await mockAdmin(page, "pagespeed_admin", { ...F.allReplies(), cache: F.CACHE_STRUCTURE_PURGE_ON });
    await openConsole(page, "pagespeed_admin", "#/caches");
    const tabs = page.getByRole("tablist", { name: "Cache views" });
    await expect(page.getByTestId("cache-answered-table")).toBeVisible();
    await expect(page.getByTestId("purge-state")).toHaveCount(0);
    const before = (await tabs.boundingBox())!.y;
    await page.getByRole("tab", { name: "Purge" }).click();
    await expect(page.getByTestId("purge-state")).toHaveText("Purging on");
    expect((await tabs.boundingBox())!.y).toBe(before);
  });

  test("with no optimizer, Purge waits for that answer too: never the with-optimizer wording first", async ({ page }) => {
    await mockAdmin(
      page,
      "pagespeed_global_admin",
      { ...F.allReplies(), config: F.CONFIG_GLOBAL, cache: F.CACHE_STRUCTURE_PURGE_ON, "v1/daemon/health": F.NOT_CONFIGURED },
      { delayMs: { "v1/daemon/health": 1500 } },
    );
    await openConsole(page, "pagespeed_global_admin", "#/caches?view=purge&url=https%3A%2F%2Fexample.test%2Fa.css");
    await expect(page.getByTestId("purge-checking")).toBeVisible();
    await expect(page.getByRole("button", { name: "Purge URL" })).toHaveCount(0);
    await expect(page.getByTestId("purge-all-hint")).toHaveText("Clears the rewrite cache for every host that shares this console's cache path.");
    await expect(page.getByTestId("cache-purge")).not.toContainText(/stored page|optimized files/i);
  });

  test("Storage: layers are described in words; their icons are hidden from screen readers", async ({ page }) => {
    await mockAdmin(page, "pagespeed_admin", { ...F.allReplies(), cache: F.CACHE_STRUCTURE });
    await openConsole(page, "pagespeed_admin", "#/caches?view=storage");
    // The layering is behind its own disclosure, closed at first.
    await expect(page.getByTestId("cache-structure")).not.toHaveAttribute("open", "");
    await expect(page.locator(".cache-list")).toBeHidden();
    await page.getByTestId("cache-structure").locator("summary").click();
    const metadata = page.locator(".cache-card", { has: page.getByRole("heading", { name: "Metadata cache", exact: true }) });
    await expect(metadata).toContainText("Two levels, written to both");
    await expect(metadata).toContainText("Shared memory (64-byte blocks)");
    await expect(metadata).toContainText("Cyclone disk cache (Small tier)");
    await expect(page.locator(".layer-kind").first()).toHaveText(/Memory|Disk|HTTP|Compressed/);
    await expect(page.locator(".layer-icon")).toHaveCount(0);
    // A cache the module sets up only with memcached or Redis is "not in use", not a gap.
    const fsmd = page.locator(".cache-card", { has: page.getByRole("heading", { name: "FileSystem metadata cache" }) });
    await expect(fsmd.locator(".badge")).toHaveText("Not in use");
    await expect(fsmd).toContainText("Set up only with memcached or Redis, to remember LoadFromFile's file checks. Nothing is missing without it.");
    await expect(page.getByTestId("cache-structure").locator("summary")).toHaveText("How each cache is layered (4 caches)");
  });

  test("Storage: a cohort column is wide enough that its layer labels do not stack four lines deep", async ({ page }) => {
    await mockAdmin(page, "pagespeed_admin", { ...F.allReplies(), cache: F.CACHE_STRUCTURE });
    await openConsole(page, "pagespeed_admin", "#/caches?view=storage");
    await page.getByTestId("cache-structure").locator("summary").click();
    const property = page.locator(".cache-card", { hasText: "Property cache" });
    // Two cohorts each carry this layer; any one of them proves the width.
    const label = property.locator(".layer", { hasText: "Shared memory (64-byte blocks)" }).locator(".layer-label").first();
    await expect(label).toBeVisible();
    const lineHeight = await label.evaluate((el) => Number.parseFloat(getComputedStyle(el).lineHeight));
    const height = await label.evaluate((el) => el.getBoundingClientRect().height);
    expect(height).toBeLessThanOrEqual(lineHeight * 2 + 1); // at most two lines
  });

  test("Storage: a malformed cache summary does not stop the page", async ({ page }) => {
    await mockAdmin(page, "pagespeed_admin", {
      ...F.allReplies(),
      cache: { status: 200, body: { caches: [{ name: "Odd Cache", summary: "A((" }], purge_enabled: false } },
    });
    await openConsole(page, "pagespeed_admin", "#/caches?view=storage");
    await page.getByTestId("cache-structure").locator("summary").click();
    await expect(page.getByRole("heading", { name: "Odd Cache" })).toBeVisible();
  });

  test("a failed read of the purged URLs is announced with its cause", async ({ page }) => {
    await mockAdmin(page, "pagespeed_admin", { ...F.allReplies(), cache: F.CACHE_STRUCTURE_PURGE_ON });
    await page.route(/\/cache\?purge_set/, (route) =>
      route.fulfill({ status: 500, contentType: "application/json", body: JSON.stringify({ error: "boom" }) }),
    );
    await openConsole(page, "pagespeed_admin", "#/caches?view=purge");
    const alert = page.getByTestId("purge-set-error");
    await expect(alert).toHaveAttribute("role", "alert");
    await expect(alert).toContainText(/^Could not read the purged URLs\. The web server/);
    await expect(alert.locator("details")).toContainText("boom");
  });
});

test.describe("Cache: purge", () => {
  const PURGE_SET =
    "Global@Tue, 15 Dec 2026 10:00:00 GMT\n" +
    "https://example.test/old.css@Tue, 15 Dec 2026 11:00:00 GMT\n" +
    "https://example.test/new.js@Tue, 15 Dec 2026 12:30:00 GMT\n";

  type Admin = "pagespeed_admin" | "pagespeed_global_admin";
  async function openPurge(
    page: Page,
    purge: (url: string) => { status: number; body: unknown },
    opts: { admin?: Admin; extra?: Partial<Record<Leaf, Responder>> } = {},
  ) {
    const admin = opts.admin ?? "pagespeed_global_admin";
    await mockAdmin(page, admin, {
      ...F.allReplies(),
      ...(admin === "pagespeed_global_admin" ? { config: F.CONFIG_GLOBAL } : {}),
      cache: F.CACHE_STRUCTURE_PURGE_ON,
      ...opts.extra,
    });
    const purged: string[] = [];
    let setReads = 0;
    await page.route(/\/cache\?purge_set/, (route) => {
      setReads++;
      return route.fulfill({ status: 200, contentType: "application/json", body: JSON.stringify({ purge_set: PURGE_SET }) });
    });
    await page.route(/\/cache\?purge=/, (route) => {
      const url = new URL(route.request().url()).searchParams.get("purge") ?? "";
      purged.push(url);
      const reply = purge(url);
      return route.fulfill({ status: reply.status, contentType: "application/json", body: JSON.stringify(reply.body) });
    });
    await openConsole(page, admin, "#/caches");
    await expect(page.getByTestId("cache-last-purge")).toBeVisible();
    await page.getByRole("tab", { name: "Purge" }).click();
    await expect(page.getByText("Purging on", { exact: true })).toBeVisible();
    return { purged, setReads: () => setReads };
  }
  const CLEARED = { success: true, rewrite: "cleared", optimizer_cache: "cleared", cache_path: "this" };

  for (const typed of ["*", "https://example.test/*"]) {
    test(`"${typed}" asks first, like Purge entire cache, and sends nothing on cancel`, async ({ page }) => {
      const { purged } = await openPurge(page, () => ({ status: 200, body: { success: true } }));
      const dialogs: string[] = [];
      page.on("dialog", (d) => {
        dialogs.push(d.message());
        void d.dismiss();
      });
      await page.getByLabel("URL to purge", { exact: true }).fill(typed);
      await page.getByRole("button", { name: "Purge URL" }).click();
      await expect.poll(() => dialogs).toEqual([
        `"${typed}" ends in *, which purges the entire cache, not only matching URLs. Continue?`,
      ]);
      await page.waitForTimeout(300);
      expect(purged).toEqual([]);
      await expect(page.getByTestId("purge-result")).toHaveCount(0);
    });
  }

  test("a confirmed URL ending in * reports the entire cache purged, as the question said", async ({ page }) => {
    const { purged } = await openPurge(page, () => ({ status: 200, body: { success: true, rewrite: "cleared", optimizer_cache: "cleared", cache_path: "unknown" } }));
    page.on("dialog", (d) => void d.accept());
    await page.getByLabel("URL to purge", { exact: true }).fill("https://example.test/*");
    await page.getByRole("button", { name: "Purge URL" }).click();
    await expect(page.getByTestId("purge-result")).toHaveText(
      /^Entire cache purged at \d\d:\d\d \("https:\/\/example\.test\/\*" ends in \*\)\. Rewrite cache and stored pages: cleared\. Optimized files: not removed yet; a file stored before this purge is not served again\.$/,
    );
    expect(purged).toEqual(["https://example.test/*"]);
  });

  test("the reach card says what a purge clears, and Purge entire cache asks first and sends nothing on cancel", async ({ page }) => {
    const { purged } = await openPurge(page, () => ({ status: 200, body: { success: true } }));
    await expect(page.getByTestId("purge-reach").locator("p")).toHaveText([
      "Purging a URL clears its rewritten copy and rewrite results.",
      "On every host that shares this console's cache path and uses the optimizer, it also clears the URL's optimized files: a file stored before the purge is not served again.",
      "Where the HTML cache is set to serve (DaemonHtmlCache serve-variants or serve-cached-html), it also clears the stored page.",
      "A purge from this console reaches the hosts that share its cache path. For a host on another cache path, purge from that host's console.",
      "The result line says what was cleared.",
      "A purge does not reach a CDN or a browser, and it takes one URL, not a pattern. A URL ending in * purges the entire cache.",
    ]);
    const dialogs: string[] = [];
    page.on("dialog", (d) => {
      dialogs.push(d.message());
      void d.dismiss();
    });
    await expect(page.getByTestId("purge-all-hint")).toHaveText(/^Clears the rewrite cache and stored pages for every host that shares this console's cache path\./);
    await page.getByRole("button", { name: "Purge entire cache" }).click();
    await expect.poll(() => dialogs).toEqual([
      "Purge the entire cache? Rewritten files, rewrite results and stored pages are cleared, which adds load on the origin until the cache refills. Optimized files are not removed yet, but a file stored before the purge is not served again.",
    ]);
    await page.waitForTimeout(300);
    expect(purged).toEqual([]);
  });

  test("a purge says what was cleared and when, and the purged URLs are read again, with their times", async ({ page }) => {
    const { purged, setReads } = await openPurge(page, () => ({ status: 200, body: CLEARED }));
    await expect(page.getByTestId("purge-url-hint")).toHaveText(
      "One full URL, with http or https, as visitors request it. A URL ending in * purges the entire cache.",
    );
    const table = page.getByTestId("purged-table");
    await expect(table.locator("thead th")).toHaveText(["URL", "Purged"]);
    // Newest first.
    await expect(table.locator("tbody td.url-cell")).toHaveText(["https://example.test/new.js", "https://example.test/old.css"]);
    await expect(table.locator("tbody time").first()).toHaveAttribute("title", "2026-12-15T12:30:00.000Z");
    await expect(page.getByTestId("purge-global")).toContainText("Entire cache last purged:");
    // One read when the page opened, one when Purge was opened.
    await expect.poll(setReads).toBe(2);
    await page.getByLabel("URL to purge", { exact: true }).fill("https://example.test/a.css");
    await page.getByRole("button", { name: "Purge URL" }).click();
    await expect(page.getByTestId("purge-result")).toHaveText(
      /^Purged https:\/\/example\.test\/a\.css at \d\d:\d\d\. Rewritten copy and rewrite results: cleared\. Stored page and optimized files: cleared\.$/,
    );
    await expect(page.getByTestId("purge-result")).toHaveAttribute("role", "status");
    await expect(page.getByTestId("purge-list-note")).toHaveText("A purged URL can stay in the console's URL list for a while after the purge.");
    expect(purged).toEqual(["https://example.test/a.css"]);
    await expect.poll(setReads).toBe(3);
  });

  test("a host the optimizer's cache did not reach reads not removed yet; another cache path makes no claim", async ({ page }) => {
    let reply: unknown = { success: true, rewrite: "cleared", optimizer_cache: "not_cleared", cache_path: "this" };
    await openPurge(page, () => ({ status: 200, body: reply }));
    await page.getByLabel("URL to purge", { exact: true }).fill("https://example.test/a.css");
    await page.getByRole("button", { name: "Purge URL" }).click();
    await expect(page.getByTestId("purge-result")).toContainText(
      "Stored page and optimized files: not removed yet; a copy stored before this purge is not served again.",
    );
    reply = { success: true, rewrite: "cleared", optimizer_cache: "not_cleared", cache_path: "other" };
    await page.getByRole("button", { name: "Purge URL" }).click();
    await expect(page.getByTestId("purge-result")).toHaveText(
      "https://example.test/a.css: its host is on another cache path of this server. Purge it from that host's console.",
    );
    await expect(page.getByTestId("purge-result")).not.toContainText("cleared");
  });

  test("no optimizer configured: nothing about stored pages or optimized files, and the result has one part", async ({ page }) => {
    await openPurge(page, () => ({ status: 200, body: { ...CLEARED, optimizer_cache: "not_cleared" } }), {
      extra: { "v1/daemon/health": F.NOT_CONFIGURED },
    });
    const view = page.getByTestId("cache-purge");
    await expect(view.getByTestId("purge-reach")).toContainText("Purging a URL clears its rewritten copy and rewrite results.");
    await expect(page.getByTestId("purge-all-hint")).toHaveText("Clears the rewrite cache for every host that shares this console's cache path.");
    await page.getByLabel("URL to purge", { exact: true }).fill("https://example.test/a.css");
    await page.getByRole("button", { name: "Purge URL" }).click();
    await expect(page.getByTestId("purge-result")).toHaveText(
      /^Purged https:\/\/example\.test\/a\.css at \d\d:\d\d\. Rewritten copy and rewrite results: cleared\.$/,
    );
    const text = (await view.textContent()) ?? "";
    expect(text).not.toMatch(/stored page|optimized files|the optimizer's cache file/i);
  });

  test("a per-host console purges its own URLs only, says so, and offers no entire-cache purge", async ({ page }) => {
    await openPurge(page, () => ({ status: 200, body: CLEARED }), { admin: "pagespeed_admin", extra: { config: F.CONFIG_VHOST } });
    await expect(page.getByTestId("purge-per-host")).toHaveText(/^This console purges URLs of .+\. Purge the entire cache from the whole-server console\.$/);
    await expect(page.getByRole("button", { name: "Purge entire cache" })).toHaveCount(0);
    await expect(page.getByTestId("purge-url-hint")).toHaveText("One full URL, with http or https, as visitors request it.");
  });

  test("a purge the module refuses says so, with its reason; a failed request says why", async ({ page }) => {
    let fail = false;
    await openPurge(page, () =>
      fail ? { status: 502, body: "Bad Gateway" } : { status: 200, body: { success: false, error: "Purging not enabled." } },
    );
    await page.getByLabel("URL to purge", { exact: true }).fill("https://example.test/a.css");
    await page.getByRole("button", { name: "Purge URL" }).click();
    await expect(page.getByTestId("purge-result")).toHaveText("Could not purge. Purging not enabled.");
    await expect(page.getByTestId("purge-result")).toHaveAttribute("role", "alert");
    fail = true;
    await page.getByRole("button", { name: "Purge URL" }).click();
    const error = page.getByTestId("purge-error");
    await expect(error).toContainText(/^Could not purge\. /);
    await expect(error).toHaveAttribute("role", "alert");
  });

  test("an empty purge history says so, and a whole-cache purge that never happened says never", async ({ page }) => {
    await mockAdmin(page, "pagespeed_admin", { ...F.allReplies(), cache: F.CACHE_STRUCTURE_PURGE_ON });
    await page.route(/\/cache\?purge_set/, (route) =>
      route.fulfill({ status: 200, contentType: "application/json", body: JSON.stringify({ purge_set: "" }) }),
    );
    await openConsole(page, "pagespeed_admin", "#/caches");
    await expect(page.getByTestId("cache-last-purge")).toHaveText(/^Entire cache last purged:\s+never\.$/);
    await page.getByRole("tab", { name: "Purge" }).click();
    await expect(page.getByTestId("purged-empty")).toHaveText("No URLs purged.");
    await expect(page.getByTestId("purge-global")).toHaveText(/^Entire cache last purged:\s+never\.$/);
  });
});

test.describe("Cache: last purge", () => {
  const noConsolePurge = (page: Page) =>
    page.route(/\/cache\?purge_set/, (route) =>
      route.fulfill({
        status: 200,
        contentType: "application/json",
        body: JSON.stringify({ purge_set: "Global@Thu, 01 Jan 1970 00:00:00 GMT\n" }),
      }),
    );

  test("a flush-file purge later than any console purge is shown on Summary as a purge of the entire cache", async ({ page }) => {
    const flushedAt = Date.UTC(2026, 11, 9, 18, 0, 0);
    await page.clock.setFixedTime(flushedAt + 11 * 86_400_000);
    const stats = F.ok({ variables: { cache_flush_timestamp_ms: flushedAt, cache_flush_count: 3 }, timestamp_ms: flushedAt });
    // The module reads the flush file only while purging is off.
    await mockAdmin(page, "pagespeed_global_admin", { ...F.allReplies(), config: F.CONFIG_GLOBAL, stats_json: stats, cache: F.CACHE_STRUCTURE });
    await noConsolePurge(page);
    await openConsole(page, "pagespeed_global_admin", "#/caches");
    await expect(page.getByTestId("cache-last-purge")).toHaveText(/^Entire cache last purged:\s+11 d ago \(by the flush file\)\.$/);
    await expect(page.getByTestId("cache-last-purge").locator("time")).toHaveAttribute("title", "2026-12-09T18:00:00.000Z");
  });

  test("with the statistics failing, no purge time is not \"never\": the line is left out", async ({ page }) => {
    await mockAdmin(page, "pagespeed_global_admin", { ...F.allReplies(), config: F.CONFIG_GLOBAL, stats_json: { status: 500, body: { error: "boom" } }, cache: F.CACHE_STRUCTURE_PURGE_ON });
    await noConsolePurge(page);
    await openConsole(page, "pagespeed_global_admin", "#/caches");
    await expect(page.getByTestId("cache-summary")).toBeVisible();
    await page.getByRole("tab", { name: "Purge" }).click();
    await expect(page.getByTestId("purged-urls")).toBeVisible();
    await expect(page.getByText(/last purged/)).toHaveCount(0);
  });
});

test.describe("Cache: storage", () => {
  const BACKEND = [
    "",
    "Shared memory metadata cache '/cache/site-a' statistics:",
    "Total get operations: 913246",
    "  hits: 837011 (91.65%)",
    "Entries used: 5453 (1.91%)",
    "Blocks used: 39436 (15.06%)",
    "",
    "Cyclone cache '/var/cache/one' statistics:",
    "Current entries: 65175",
    "Write buffer wraps: 26",
    "",
    "Cyclone cache '/var/cache/two' statistics:",
    "Current entries: 9604",
    "Write buffer wraps: 0",
  ].join("\n");
  const CACHE = F.ok({
    ...(F.CACHE_STRUCTURE.body as Record<string, unknown>),
    backend_stats: BACKEND,
    cache_files: [
      { path: "/var/cache/one", configured_size_bytes: 1_073_741_824, reported_size_bytes: 524_288_000, write_buffer_wraps: 26 },
      { path: "/var/cache/two", configured_size_bytes: 1_073_741_824, reported_size_bytes: 471_859_200, write_buffer_wraps: 0 },
    ],
  });
  const STATS = F.ok({
    variables: { shm_cache_hits: 835_011, shm_cache_misses: 78_235, file_cache_small_hits: 4_546, file_cache_small_misses: 73_689 },
    maxlength: 4,
  });
  const HIST = (name: string, count: number, median: number, p90: number) => ({
    name, count, avg: null, stddev: null, min: null, median, max: null, p90, p95: null, p99: null, buckets: [],
  });
  const HISTOGRAMS = F.ok({
    histograms: [HIST("shm_cache_hit_latency_us", 836_000, 13.2, 57), HIST("file_cache_small_hit_latency_us", 4_546, 763, 30_400)],
  });
  const config = (text: string) => F.ok({ config: text, effective_config: text, scope: "global", host: "", per_host_statistics: true });

  async function openStorage(page: Page, extra: Partial<Record<Leaf, Responder>> = {}) {
    const histogramReads: string[] = [];
    page.on("request", (r) => {
      if (/\/histograms/.test(r.url())) histogramReads.push(new URL(r.url()).search);
    });
    await mockAdmin(page, "pagespeed_global_admin", {
      ...F.allReplies(),
      config: config(""),
      cache: CACHE,
      stats_json: STATS,
      histograms: HISTOGRAMS,
      "v1/daemon/stats": F.ok({ cache: { entries: 1379, size_bytes: 243_000_000 } }),
      ...extra,
    });
    await openConsole(page, "pagespeed_global_admin", "#/caches?view=storage");
    await expect(page.getByTestId("storage-table")).toBeVisible();
    return { histogramReads };
  }

  test("where the cache is kept: one row per store, sizes as the files report them, overwrites as a state", async ({ page }) => {
    const { histogramReads } = await openStorage(page);
    const table = page.getByTestId("storage-table");
    await expect(table.locator("thead th")).toHaveText(["Store", "Holds", "Size the cache file reports", "Entries", "Overwrites", "Sized by"]);
    await expect(table.locator("tbody th")).toHaveText([
      "The optimizer's cache file",
      "The module's cache file, cache path 1/var/cache/one",
      "The module's cache file, cache path 2/var/cache/two",
      "Shared-memory metadata cachein front of the module's cache file",
    ]);
    await expect(page.getByTestId("cache-wraps")).toHaveText(["Has wrapped", "Not wrapped yet"]);
    // Three cache files are listed: the note under them counts none of them.
    await expect(page.getByTestId("storage-sized-note")).toHaveText("Each cache file is sized by its own setting, named under Sized by.");
    await expect(table.locator('tr[data-store="shm"] td').nth(1)).toHaveText("15% of blocks in use");
    await expect(table.locator('tr[data-store="optimizer"] td').nth(3)).toHaveText("");
    // The optimizer counts its store's objects; a cache file's size stands beside its configured size.
    await expect(table.locator('tr[data-store="optimizer"] td').nth(2)).toHaveText("1,379 stored objects");
    await expect(table.locator('tr[data-store="module"]').first().locator("td").nth(1)).toHaveText("500 MB of 1.00 GB configured");
    // Memory's hits as the module counts them, and those the cache found but could not use.
    await expect(page.getByTestId("storage-not-usable")).toHaveText(
      "Found in memory but not usable: 2,000. The raw counters below count these as hits, so their memory share is higher.",
    );
    await expect(page.getByTestId("storage-wrapped-note")).toHaveText(
      "The write position has wrapped: new entries are written over the oldest ones. That is normal for a busy server.",
    );
    await expect(page.getByTestId("storage-scope")).toHaveText("Whole server");
    await expect(page.locator("main")).not.toContainText(/evict/i);
    // Lookups: memory, then disk, then neither, with the lookup-time rule.
    const lookups = page.getByTestId("storage-lookups-table");
    await expect(lookups.locator("tbody tr")).toHaveCount(3);
    await expect(lookups.locator('tr[data-step="memory"]')).toContainText("typically 13.2 µs");
    await expect(lookups.locator('tr[data-step="disk"]').getByRole("link")).toHaveText("half under 763 µs, nine in ten under 30.4 ms");
    await expect(page.getByTestId("storage-per-thousand")).toHaveText(/^Of every 1,000 lookups, 914 were answered by memory, 5 by disk and 81 by neither\./);
    await expect(page.getByTestId("storage-lookups-bar")).toBeVisible();
    // One histogram read, of the two lookup-time histograms only.
    expect(histogramReads).toEqual(["?names=shm_cache_hit_latency_us,file_cache_small_hit_latency_us"]);
  });

  test("at 1024 px the store table fits its card: what a store holds moves under its name", async ({ page }) => {
    await page.setViewportSize({ width: 1024, height: 900 });
    await openStorage(page);
    const table = page.getByTestId("storage-table");
    await expect(table.locator("thead th").nth(1)).toBeHidden();
    expect(await table.evaluate((t) => t.closest(".table-frame")!.scrollWidth <= t.closest(".table-frame")!.clientWidth + 1)).toBe(true);
    const head = table.locator('tr[data-store="shm"] th');
    const holds = (await table.locator('tr[data-store="shm"] td').first().textContent())!.trim();
    expect(holds.length).toBeGreaterThan(10);
    expect(await head.evaluate((th) => getComputedStyle(th, "::after").content)).toBe(JSON.stringify(holds));
    // A lookup step stays on one line; the share column is "Share".
    const lookups = page.getByTestId("storage-lookups-table");
    await expect(lookups.locator("thead th").nth(3)).toHaveText("Share");
    const memory = lookups.locator('tr[data-step="memory"] th');
    const lines = await memory.evaluate((th) => {
      // The step's words (the swatch before them is drawn on its own box).
      const r = document.createRange();
      r.selectNodeContents(th.lastChild!);
      return new Set([...r.getClientRects()].map((b) => Math.round(b.top))).size;
    });
    expect(lines).toBe(1);
  });

  for (const width of [390, 320]) {
    test(`on a ${width} px phone each store's card keeps every value inside its frame`, async ({ page }) => {
      await page.setViewportSize({ width, height: 900 });
      await openStorage(page);
      for (const id of ["storage-table", "storage-lookups-table"]) {
        const table = page.getByTestId(id);
        await expect(table.locator("tbody tr").first()).toBeVisible();
        const outside = await table.evaluate((t) => {
          const frame = t.closest(".table-frame")!.getBoundingClientRect();
          const bad: string[] = [];
          for (const row of t.querySelectorAll("tbody tr")) {
            for (const cell of row.querySelectorAll<HTMLElement>("th, td, .cell-value")) {
              const r = cell.getBoundingClientRect();
              const name = `${row.getAttribute("data-store") ?? row.getAttribute("data-step")} ${cell.getAttribute("data-label") ?? cell.className}`;
              if (r.left < frame.left - 0.5 || r.right > frame.right + 0.5) bad.push(`${name}: ${r.left}-${r.right} outside ${frame.left}-${frame.right}`);
              if (cell.scrollWidth > cell.clientWidth + 1) bad.push(`${name}: content ${cell.scrollWidth} wider than ${cell.clientWidth}`);
            }
          }
          return bad;
        });
        expect(outside, id).toEqual([]);
      }
      // The store's name and its path stack: the path starts under the name, not beside it.
      const head = page.getByTestId("storage-table").locator('tr[data-store="module"] th').first();
      const name = await head.evaluate((th) => {
        const range = document.createRange();
        range.selectNodeContents(th.firstChild!);
        return range.getBoundingClientRect().bottom;
      });
      const path = (await head.locator(".row-note").boundingBox())!;
      expect(path.y).toBeGreaterThanOrEqual(name - 1);
      // A lookup step's swatch sits beside its name.
      const step = page.getByTestId("storage-lookups-table").locator('tr[data-step="memory"] th');
      const swatch = (await step.locator(".split-swatch").boundingBox())!;
      const stepBox = (await step.boundingBox())!;
      expect(swatch.x - stepBox.x).toBeLessThan(24);
    });
  }

  test("the structure list and the raw counters are plain cards: a title, no band; counters as label and value rows", async ({ page }) => {
    await openStorage(page);
    await page.getByTestId("cache-structure").locator("summary").click();
    const card = page.locator(".cache-card").first();
    await expect(card).toBeVisible();
    // The title sits on the card's own surface, not on a grey band.
    const header = card.locator(".cache-header");
    expect(await header.evaluate((el) => getComputedStyle(el).backgroundColor)).toBe("rgba(0, 0, 0, 0)");
    expect(await header.evaluate((el) => getComputedStyle(el).borderBottomStyle)).toBe("none");
    await page.getByTestId("cache-raw-counters").locator("summary").click();
    const counters = page.getByTestId("cache-raw-counters").locator("table.data-inline");
    await expect(counters).toBeVisible();
    const row = counters.locator("tbody tr", { hasText: "Current entries" }).first();
    await expect(row.locator("th")).toHaveAttribute("scope", "row");
    // The value sits next to its label, at the right of its column.
    await expect(row.locator("td.num")).toHaveCSS("text-align", "right");
    // The table takes its content's width: the values are not pushed to the card's far edge.
    const table = (await counters.boundingBox())!;
    const frame = (await page.getByTestId("cache-raw-counters").boundingBox())!;
    expect(table.width).toBeLessThan(frame.width * 0.75);
  });

  test("a console public by configuration shows each cache path by its number, no path", async ({ page }) => {
    await openStorage(page, { config: config("Options\n  PublicAdminAccess (paa)   on\n") });
    await expect(page.getByTestId("storage-table").locator("tbody th").nth(1)).toHaveText("The module's cache file, cache path 1");
    await expect(page.getByTestId("storage-where")).not.toContainText("/var/cache/");
  });

  test("an external cache in the configuration gets its own row", async ({ page }) => {
    await openStorage(page, { config: config("Options\n  MemcachedServers (ams)   cache-a.test:11211\n") });
    const row = page.getByTestId("storage-table").locator('tr[data-store="external"]');
    await expect(row.locator("th")).toHaveText("memcached");
    await expect(row).toContainText("Outside this server. This console shows no size for it.");
  });

  test("no optimizer configured: no optimizer row and nothing about stored pages or optimized files", async ({ page }) => {
    await openStorage(page, { "v1/daemon/stats": F.NOT_CONFIGURED, "v1/daemon/health": F.NOT_CONFIGURED });
    await expect(page.getByTestId("storage-no-optimizer")).toHaveText(
      "No optimizer is configured on this server, so the HTML cache and the optimizer's cache are not in use.",
    );
    await expect(page.getByTestId("storage-table").locator('tr[data-store="optimizer"]')).toHaveCount(0);
    const text = (await page.getByTestId("cache-storage").textContent()) ?? "";
    expect(text).not.toMatch(/stored page|optimized files|the optimizer's cache file/i);
  });
});

test.describe("Cache: summary", () => {
  const SERVING = "Options\n  DaemonHtmlCache (dhc)   serve-cached-html\n  InPlaceResourceOptimization (ipro)   on\n";
  const VARS: Record<string, number> = {
    daemon_html_served_html: 26_705,
    daemon_html_agent_class_c3: 21_800,
    daemon_html_agent_class_c4: 47_406,
    daemon_html_lookup_served_agent: 8_100,
    daemon_html_lookup_served_browser: 18_452,
    daemon_html_lookup_miss_agent: 6_000,
    daemon_html_lookup_miss_browser: 12_558,
    ipro_daemon_served_css: 85,
    ipro_daemon_served_js: 8,
    ipro_daemon_served_image: 113,
    ipro_daemon_served_original_css: 10,
    ipro_daemon_served_original_js: 2,
    ipro_daemon_served_original_image: 20,
    ipro_daemon_fallthrough_css: 15,
    ipro_daemon_fallthrough_js: 1,
    ipro_daemon_fallthrough_image: 20,
    cache_hits: 67,
    cache_misses: 72,
    cache_expirations: 41,
  };
  const stats = (vars: Record<string, number>) => F.ok({ variables: vars, maxlength: 4, timestamp_ms: Date.now() });
  const config = (text: string) => F.ok({ config: text, effective_config: text, scope: "vhost", host: "site-a.test:80", per_host_statistics: true });
  const ARMED = F.ok({ available: true, persisted: true, state: "armed", mode: "serve-cached-html", unreadable: false, record: { generation: "1", state: "armed", counter: "none", trip_time_s: 0 }, write_pending: false });

  async function openSummary(page: Page, extra: Partial<Record<Leaf, Responder>> = {}) {
    await mockAdmin(page, "pagespeed_admin", {
      ...F.allReplies(),
      config: config(SERVING),
      stats_json: stats(VARS),
      html_cache_breaker: ARMED,
      cache: F.CACHE_STRUCTURE_PURGE_ON,
      ...extra,
    });
    await openConsole(page, "pagespeed_admin", "#/caches");
    await expect(page.getByTestId("cache-answered-table")).toBeVisible();
  }

  test("what the cache answered: one figure per feature, on its own base, under two store heads", async ({ page }) => {
    await page.setViewportSize({ width: 1440, height: 900 });
    await openSummary(page);
    const table = page.getByTestId("cache-answered-table");
    await expect(table.locator("thead th")).toHaveText(["Feature", "From the cache", "Out of"]);
    await expect(page.getByTestId("cache-group-head")).toHaveText(["Kept in the optimizer's cache", "Kept in the module's cache (FileCachePath)"]);
    await expect(table.locator("tbody th[scope=row] > a")).toHaveText(["HTML cache (experimental)", "In-place optimization", "Rewritten files and their inputs"]);
    await expect(page.getByTestId("cache-pages-served")).toHaveText("38%");
    // Served from the cache is the hit rate's numerator: 8,100 + 18,452 lookups served.
    await expect(table.locator('tr[data-feature="html-cache"]')).toContainText("26,552 of 69,206 HTML pages answered");
    await expect(page.getByTestId("cache-html-hit-rate")).toHaveText("HTML cache hit rate: 59% of 45,110 pages looked up");
    await expect(page.getByTestId("cache-files-served")).toHaveText("87%");
    await expect(page.getByTestId("cache-files-split")).toHaveText("206 optimized (75%, 'Served optimized' on Overview and Savings), 32 as the stored original");
    await expect(page.getByTestId("cache-files-fresh")).toHaveText("48%");
    await expect(table.locator('tr[data-feature="rewritten-files"]')).toContainText("67 of 139 file lookups in the HTTP cache; found but expired: 41");
    // No sum row, no meter, no time cell, nothing called an eviction.
    await expect(table.locator("tfoot")).toHaveCount(0);
    await expect(page.getByTestId("cache-summary").locator("meter, progress, .bar-fill")).toHaveCount(0);
    await expect(page.getByTestId("cache-summary")).not.toContainText(/evict/i);
    // The answer is at the top: the last purge and the three figures end within the first 700 px; the map follows the table.
    for (const id of ["cache-last-purge", "cache-pages-served", "cache-files-served", "cache-files-fresh"]) {
      const b = await page.getByTestId(id).boundingBox();
      expect(b!.y + b!.height, id).toBeLessThanOrEqual(700);
    }
    const tableBox = await table.boundingBox();
    const mapBox = await page.locator("#cache-summary-map-title").boundingBox();
    expect(mapBox!.y).toBeGreaterThan(tableBox!.y + tableBox!.height);
    await expect(page.getByTestId("cache-answered-notes")).toContainText("Each row is counted in its own unit, so the rows do not add up to one rate.");
  });

  for (const width of [390, 320]) {
    test(`a ${width} px phone card prints each figure's name beside it, never the column heads`, async ({ page }) => {
      await page.setViewportSize({ width, height: 844 });
      await openSummary(page);
      const table = page.getByTestId("cache-answered-table");
      const labels = await table.locator("tbody td").evaluateAll((cells) => cells.map((c) => getComputedStyle(c, "::before").content));
      expect(labels.every((c) => c === "none" || c === "normal")).toBe(true);
      for (const [id, figureName] of [
        ["cache-pages-served", "Pages served from the cache"],
        ["cache-files-served", "Files served from the cache"],
        ["cache-files-fresh", "found fresh"],
      ]) {
        const cell = page.getByTestId(id).locator("xpath=..");
        const nameBox = (await cell.locator(".figure-name").boundingBox())!;
        const figureBox = (await page.getByTestId(id).boundingBox())!;
        await expect(cell.locator(".figure-name")).toHaveText(figureName);
        // Side by side, the name first: the figure starts beside the name, not under it.
        expect(nameBox.x + nameBox.width).toBeLessThanOrEqual(figureBox.x + 0.5);
        expect(figureBox.y).toBeLessThan(nameBox.y + nameBox.height);
      }
    });
  }

  test("the HTML cache row is the way to the HTML cache page", async ({ page }) => {
    await openSummary(page);
    await page.getByTestId("cache-html-link").click();
    await expect(page).toHaveURL(/#\/html-cache$/);
    await expect(page.getByRole("heading", { level: 1 })).toHaveText("HTML cache (experimental)");
    // The HTML cache is a sidebar entry of its own: that entry is the current page.
    await expect(page.getByTestId("nav-html-cache")).toHaveAttribute("aria-current", "page");
  });

  test("no optimizer configured: one line stands in for the first group, and the map mutes its lanes", async ({ page }) => {
    await openSummary(page, { "v1/daemon/health": F.NOT_CONFIGURED });
    await expect(page.getByTestId("cache-no-optimizer")).toHaveText(
      "No optimizer is configured on this server, so the HTML cache and the optimizer's cache are not in use. " +
        "In-place optimization runs in the module here: its files are kept in the rewrite cache and counted in 'Rewritten files and their inputs'.",
    );
    await expect(page.getByTestId("cache-group-head")).toHaveText(["Kept in the module's cache (FileCachePath)"]);
    await expect(page.getByTestId("cache-pages-served")).toHaveCount(0);
    await expect(page.getByTestId("cache-files-served")).toHaveCount(0);
  });

  test("HTML cache off on this host: the row is muted and says so; in-place is drawn as usual", async ({ page }) => {
    await openSummary(page, { config: config("Options\n  InPlaceResourceOptimization (ipro)   on\n"), stats_json: stats({ ...VARS, daemon_html_served_html: 0 }) });
    await expect(page.getByTestId("cache-pages-served")).toHaveText("Off on this host.");
    await expect(page.getByTestId("cache-files-served")).toHaveText("87%");
  });

  test("a server with no HTML cache at all draws no HTML cache row, never 0%", async ({ page }) => {
    const { daemon_html_served_html: _a, daemon_html_agent_class_c3: _b, daemon_html_agent_class_c4: _c, daemon_html_lookup_served_agent: _d, daemon_html_lookup_served_browser: _e, daemon_html_lookup_miss_agent: _f, daemon_html_lookup_miss_browser: _g, ...rest } = VARS;
    await openSummary(page, { config: config(""), stats_json: stats(rest), html_cache_breaker: F.ok({ available: false }) });
    await expect(page.getByTestId("cache-html-link")).toHaveCount(0);
    await expect(page.getByTestId("cache-files-served")).toHaveText("87%");
  });

  test("how long each is kept is folded away, and says it as defaults", async ({ page }) => {
    await openSummary(page);
    const kept = page.getByTestId("cache-kept");
    await expect(kept).not.toHaveAttribute("open", "");
    await kept.locator("summary").click();
    await expect(kept.locator("dt")).toHaveText(["HTML cache pages", "Optimized files", "Rewrite results"]);
  });
});

test("Summary says what share of optimizations missed their page's deadline, only when some did", async ({ page }) => {
  const base = F.allReplies().stats_json as { body: { variables: Record<string, number> } };
  const stats = (missed: number) =>
    F.ok({ ...base.body, variables: { ...base.body.variables, rewrite_cached_output_hits: 199_000, rewrite_cached_output_missed_deadline: missed } });
  await mockAdmin(page, "pagespeed_admin", { ...F.allReplies(), stats_json: stats(1_000) });
  await openConsole(page, "pagespeed_admin", "#/caches");
  await expect(page.getByTestId("cache-missed-deadline")).toHaveText(
    "Optimizations that missed their page's deadline: 1,000 of 200,000 (0.5%). Those resources were sent as they were on that page, and the result was kept for the next request.",
  );
  await mockAdmin(page, "pagespeed_admin", { ...F.allReplies(), stats_json: stats(0) });
  await page.reload();
  await expect(page.getByTestId("cache-answered-table")).toBeVisible();
  await expect(page.getByTestId("cache-missed-deadline")).toHaveCount(0);
});

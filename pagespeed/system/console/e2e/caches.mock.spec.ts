// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.

// The Caches page. Self-contained (support/mock-admin.ts); run after build.sh.

import { expect, test } from "@playwright/test";
import * as F from "./support/fixtures";
import { mockAdmin, openConsole } from "./support/mock-admin";

test.use({ locale: "en-US", timezoneId: "UTC" });

test.describe("Caches", () => {
  test("the views are a tablist operated with the arrow keys", async ({ page }) => {
    await mockAdmin(page, "pagespeed_admin", { ...F.allReplies(), cache: F.CACHE_STRUCTURE_PURGE_ON });
    await openConsole(page, "pagespeed_admin", "#/caches");
    const tabs = page.getByRole("tablist", { name: "Cache views" }).getByRole("tab");
    await expect(tabs).toHaveText(["Cache structure", "Cache lookup", "Purge"]);
    await expect(tabs.nth(0)).toHaveAttribute("aria-selected", "true");
    await tabs.nth(0).focus();
    await page.keyboard.press("ArrowRight");
    await expect(tabs.nth(1)).toBeFocused();
    await expect(tabs.nth(1)).toHaveAttribute("aria-selected", "true");
    await expect(page.getByRole("tabpanel", { name: "Cache lookup" })).toBeVisible();
    await page.keyboard.press("End");
    await expect(tabs.nth(2)).toBeFocused();
    await page.keyboard.press("Home");
    await expect(tabs.nth(0)).toBeFocused();
  });

  test("with purging off, the purge views are hidden and the page says how to turn it on", async ({ page }) => {
    await mockAdmin(page, "pagespeed_admin", { ...F.allReplies(), cache: F.CACHE_STRUCTURE });
    await openConsole(page, "pagespeed_admin", "#/caches");
    await expect(page.getByRole("tablist", { name: "Cache views" }).getByRole("tab")).toHaveText([
      "Cache structure",
      "Cache lookup",
    ]);
    const off = page.getByTestId("purge-disabled-note");
    await expect(off.locator("p").first()).toHaveText("Purging is off. Turn it on with EnableCachePurge on.");
    await expect(off.getByTestId("snippet-code")).toContainText("EnableCachePurge on");
    await expect(page.getByText("Purging off", { exact: true })).toBeVisible();
  });

  test("layers are described in words; their icons are hidden from screen readers", async ({ page }) => {
    await mockAdmin(page, "pagespeed_admin", { ...F.allReplies(), cache: F.CACHE_STRUCTURE });
    await openConsole(page, "pagespeed_admin", "#/caches");
    const metadata = page.locator(".cache-card", { has: page.getByRole("heading", { name: "Metadata cache", exact: true }) });
    await expect(metadata).toContainText("Write-through (L1, then L2)");
    await expect(metadata).toContainText("Shared memory (64-byte blocks)");
    await expect(metadata).toContainText("Cyclone disk cache (Small tier)");
    await expect(page.locator(".layer-kind").first()).toHaveText(/Memory|Disk|HTTP|Compressed/);
    await expect(page.locator(".layer-icon")).toHaveCount(0);
  });

  test("a cohort column is wide enough that its layer labels do not stack four lines deep", async ({ page }) => {
    await mockAdmin(page, "pagespeed_admin", { ...F.allReplies(), cache: F.CACHE_STRUCTURE });
    await openConsole(page, "pagespeed_admin", "#/caches");
    const property = page.locator(".cache-card", { hasText: "Property cache" });
    // Two cohorts each carry this layer; any one of them proves the width.
    const label = property.locator(".layer", { hasText: "Shared memory (64-byte blocks)" }).locator(".layer-label").first();
    await expect(label).toBeVisible();
    const lineHeight = await label.evaluate((el) => Number.parseFloat(getComputedStyle(el).lineHeight));
    const height = await label.evaluate((el) => el.getBoundingClientRect().height);
    expect(height).toBeLessThanOrEqual(lineHeight * 2 + 1); // at most two lines
  });

  test("a malformed cache summary does not stop the page", async ({ page }) => {
    await mockAdmin(page, "pagespeed_admin", {
      ...F.allReplies(),
      cache: { status: 200, body: { caches: [{ name: "Odd Cache", summary: "A((" }], purge_enabled: false } },
    });
    await openConsole(page, "pagespeed_admin", "#/caches");
    await expect(page.getByRole("heading", { name: "Odd Cache" })).toBeVisible();
  });

  test("a lookup result with an error is announced", async ({ page }) => {
    await mockAdmin(page, "pagespeed_admin", F.allReplies());
    await page.route(/\/cache\?url=/, (route) =>
      route.fulfill({
        status: 200,
        contentType: "application/json",
        body: JSON.stringify({ url: "https://example.test/x.jpg", error: "not found in cache" }),
      }),
    );
    await openConsole(page, "pagespeed_admin", "#/caches");
    await page.getByRole("tab", { name: "Cache lookup" }).click();
    await page.getByLabel("URL to look up", { exact: true }).fill("https://example.test/x.jpg");
    await page.getByRole("button", { name: "Look up", exact: true }).click();
    const alert = page.getByRole("alert").filter({ hasText: "not found in cache" });
    await expect(alert).toBeVisible();
  });

  test("a failed read of the purged URLs is announced with its cause", async ({ page }) => {
    await mockAdmin(page, "pagespeed_admin", { ...F.allReplies(), cache: F.CACHE_STRUCTURE_PURGE_ON });
    await page.route(/\/cache\?new_set=/, (route) =>
      route.fulfill({ status: 500, contentType: "application/json", body: JSON.stringify({ error: "boom" }) }),
    );
    await openConsole(page, "pagespeed_admin", "#/caches");
    await page.getByRole("tab", { name: "Purge" }).click();
    const alert = page.getByTestId("purge-set-error");
    await expect(alert).toHaveAttribute("role", "alert");
    await expect(alert).toContainText(/^Could not read the purged URLs\. The web server/);
    await expect(alert.locator("details")).toContainText("boom");
  });
});

test.describe("Caches: purge", () => {
  const PURGE_SET =
    "Global@Tue, 15 Dec 2026 10:00:00 GMT\n" +
    "https://example.test/old.css@Tue, 15 Dec 2026 11:00:00 GMT\n" +
    "https://example.test/new.js@Tue, 15 Dec 2026 12:30:00 GMT\n";

  async function openPurge(page: import("@playwright/test").Page, purge: (url: string) => { status: number; body: unknown }) {
    await mockAdmin(page, "pagespeed_admin", { ...F.allReplies(), cache: F.CACHE_STRUCTURE_PURGE_ON });
    const purged: string[] = [];
    let setReads = 0;
    await page.route(/\/cache\?new_set=/, (route) => {
      setReads++;
      return route.fulfill({ status: 200, contentType: "application/json", body: JSON.stringify({ purge_set: PURGE_SET }) });
    });
    await page.route(/\/cache\?purge=/, (route) => {
      const url = new URL(route.request().url()).searchParams.get("purge") ?? "";
      purged.push(url);
      const reply = purge(url);
      return route.fulfill({ status: reply.status, contentType: "application/json", body: JSON.stringify(reply.body) });
    });
    await openConsole(page, "pagespeed_admin", "#/caches");
    await expect(page.getByText("Purging on", { exact: true })).toBeVisible();
    await page.getByRole("tab", { name: "Purge" }).click();
    return { purged, setReads: () => setReads };
  }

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
    const { purged } = await openPurge(page, () => ({ status: 200, body: { success: true } }));
    page.on("dialog", (d) => void d.accept());
    await page.getByLabel("URL to purge", { exact: true }).fill("https://example.test/*");
    await page.getByRole("button", { name: "Purge URL" }).click();
    await expect(page.getByTestId("purge-result")).toHaveText(
      /^Purged the entire cache at \d\d:\d\d:\d\d \("https:\/\/example\.test\/\*" ends in \*\)\.$/,
    );
    expect(purged).toEqual(["https://example.test/*"]);
  });

  test("Purge entire cache asks first and sends nothing on cancel", async ({ page }) => {
    const { purged } = await openPurge(page, () => ({ status: 200, body: { success: true } }));
    const dialogs: string[] = [];
    page.on("dialog", (d) => {
      dialogs.push(d.message());
      void d.dismiss();
    });
    await expect(page.getByText("Every cached resource is fetched and optimized again. Expect extra load on the origin while the cache refills.")).toBeVisible();
    await page.getByRole("button", { name: "Purge entire cache" }).click();
    await expect.poll(() => dialogs).toEqual([
      "Purge the entire cache? Every cached resource is fetched and optimized again, which adds load on the origin until the cache refills.",
    ]);
    await page.waitForTimeout(300);
    expect(purged).toEqual([]);
  });

  test("a purge says what was purged and when, and the purged URLs are read again, with their times", async ({ page }) => {
    const { purged, setReads } = await openPurge(page, () => ({ status: 200, body: { success: true } }));
    await expect(page.getByTestId("purge-url-hint")).toHaveText(
      "Purges one URL from the module's cache. A URL ending in * purges the entire cache.",
    );
    const table = page.getByTestId("purged-table");
    await expect(table.locator("thead th")).toHaveText(["URL", "Purged"]);
    // Newest first.
    await expect(table.locator("tbody td.url-cell")).toHaveText(["https://example.test/new.js", "https://example.test/old.css"]);
    await expect(table.locator("tbody time").first()).toHaveAttribute("title", "2026-12-15T12:30:00.000Z");
    await expect(page.getByTestId("purge-global")).toContainText("Entire cache last purged:");
    await expect.poll(setReads).toBe(1);
    await page.getByLabel("URL to purge", { exact: true }).fill("https://example.test/a.css");
    await page.getByRole("button", { name: "Purge URL" }).click();
    await expect(page.getByTestId("purge-result")).toHaveText(
      /^Purged https:\/\/example\.test\/a\.css at \d\d:\d\d:\d\d\. It is fetched again on the next request\.$/,
    );
    expect(purged).toEqual(["https://example.test/a.css"]);
    await expect.poll(setReads).toBe(2);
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
    await page.route(/\/cache\?new_set=/, (route) =>
      route.fulfill({ status: 200, contentType: "application/json", body: JSON.stringify({ purge_set: "" }) }),
    );
    await openConsole(page, "pagespeed_admin", "#/caches");
    await page.getByRole("tab", { name: "Purge" }).click();
    await expect(page.getByTestId("purged-empty")).toHaveText("No URLs purged.");
    await expect(page.getByTestId("purge-global")).toHaveText(/^Entire cache last purged:\s+never$/);
  });
});

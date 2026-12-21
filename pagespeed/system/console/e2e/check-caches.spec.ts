// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.

import { test, expect, type Page } from "@playwright/test";
import { LIVE_BASE } from "./support/live";

const BASE = LIVE_BASE;

// The per-vhost console looks up only URLs of the host and port it serves,
// and refuses any other with a 403.  Lookups therefore use a URL on the
// console's own origin; FOREIGN_URLS keep the refusal covered.
const OWN_URL = new URL("/test.jpg", BASE);
const OWN_PORT = Number(OWN_URL.port || (OWN_URL.protocol === "https:" ? 443 : 80));
const FOREIGN_URLS = [
  // Another host.
  "http://foreign-host.example.test/test.jpg",
  // The console's own host on another port.
  `${OWN_URL.protocol}//${OWN_URL.hostname}:${OWN_PORT + 1}/test.jpg`,
];

async function openCache(page: Page, query = "") {
  await page.goto(`${BASE}#/caches${query}`);
  await expect(page.getByRole("heading", { level: 1, name: "Cache" })).toBeVisible({ timeout: 10000 });
  await expect(tab(page, "Summary")).toBeVisible({ timeout: 10000 });
}

function tab(page: Page, label: string) {
  return page.getByRole("tab", { name: label, exact: true });
}

// The Purge view offers its form only where the server has purging enabled. The badge says it once the page
// knows; until then the view draws no form, so the answer is read from the settled badge, not from the form.
async function purgeEnabled(page: Page): Promise<boolean> {
  const badge = page.getByTestId("purge-state");
  await expect(badge).toHaveText(/^Purging (on|off)$/, { timeout: 10000 });
  await expect(page.getByTestId("purge-reach")).toBeVisible({ timeout: 10000 });
  return (await badge.textContent())?.trim() === "Purging on";
}

/** The text of a panel, as words: never raw JSON or a stringified object. */
async function expectWords(page: Page, testid: string) {
  const content = (await page.getByTestId(testid).textContent()) ?? "";
  expect(content).not.toContain("[object Object]");
  expect(content).not.toContain('"caches"');
  expect(content).not.toContain("undefined");
  expect(content).not.toContain("NaN");
}

test.describe("Cache page", () => {
  test("three views, Summary first", async ({ page }) => {
    await openCache(page);
    await expect(page.getByRole("tablist", { name: "Cache views" }).getByRole("tab")).toHaveText(["Summary", "Purge", "Storage"]);
    await expect(tab(page, "Summary")).toHaveAttribute("aria-selected", "true");
  });

  test("Summary says what the cache answered, from the module's counters", async ({ page }) => {
    await openCache(page);
    await expect(page.getByTestId("cache-answered-table")).toBeVisible({ timeout: 10000 });
    await expect(page.getByTestId("cache-last-purge")).toContainText("Entire cache last purged:");
    // The module's group is always there; the optimizer's group or its stand-in line, as this server has it.
    await expect(page.getByTestId("cache-group-head").last()).toHaveText("Kept in the module's cache (FileCachePath)");
    await expect(page.getByTestId("cache-files-fresh")).toBeVisible();
    await expect(page.getByTestId("cache-map")).toBeVisible();
    await expectWords(page, "cache-summary");
  });

  test("Storage says where the cache is kept", async ({ page }) => {
    await openCache(page, "?view=storage");
    await expect(tab(page, "Storage")).toHaveAttribute("aria-selected", "true");
    const table = page.getByTestId("storage-table");
    await expect(table).toBeVisible({ timeout: 10000 });
    await expect(table.locator("thead th")).toHaveText(["Store", "Holds", "Size the cache file reports", "Entries", "Overwrites", "Sized by"]);
    // A file cache path is configured on the test server: one row for the module's cache file, with its wrap state.
    await expect(table.locator('tr[data-store="module"]').first()).toBeVisible();
    await expect(page.getByTestId("cache-wraps").first()).toHaveText(/^(Has wrapped|Not wrapped yet)$/);
    // The cache structure follows, behind its own disclosure.
    await page.getByTestId("cache-structure").locator("summary").click();
    await expect(page.getByRole("heading", { name: "HTTP cache" })).toBeVisible();
    await expect(page.getByRole("heading", { name: "Metadata cache", exact: true })).toBeVisible();
    await expect(page.getByRole("heading", { name: "Property cache", exact: true })).toBeVisible();
    await expectWords(page, "cache-storage");
    expect((await page.getByTestId("cache-storage").textContent()) ?? "").toContain("Cyclone");
  });

  test("Purge says what a purge clears, and offers the form where purging is on", async ({ page }) => {
    await openCache(page, "?view=purge");
    await expect(page.getByTestId("purge-reach")).toContainText("Purging a URL clears its rewritten copy and rewrite results.");
    if (!(await purgeEnabled(page))) {
      await expect(page.getByTestId("purge-disabled-note")).toContainText("EnableCachePurge");
      return;
    }
    const input = page.locator("#purge-url");
    await expect(input).toHaveAttribute("type", "text");
    const purgeBtn = page.getByRole("button", { name: "Purge URL" });
    await expect(purgeBtn).toBeDisabled();
    await input.fill(OWN_URL.href);
    await expect(purgeBtn).toBeEnabled();
    // The per-host console purges its own URLs only: no entire-cache purge here.
    await expect(page.getByRole("button", { name: "Purge entire cache" })).toHaveCount(0);
  });

  test("Purge lists the purged URLs where purging is on", async ({ page }) => {
    await openCache(page, "?view=purge");
    test.skip(!(await purgeEnabled(page)), "purging is not enabled on this server");
    const purged = page.getByTestId("purged-urls");
    await expect(purged.getByRole("button", { name: "Refresh", exact: true })).toBeVisible({ timeout: 10000 });
    await expect(page.getByText("Loading purged URLs…")).toHaveCount(0, { timeout: 10000 });
    await expectWords(page, "purged-urls");
    expect((await purged.textContent()) ?? "").toContain("Entire cache last purged:");
  });

  test("a purge says what it cleared, in the module's words", async ({ page }) => {
    await openCache(page, `?view=purge&url=${encodeURIComponent(OWN_URL.href)}`);
    test.skip(!(await purgeEnabled(page)), "purging is not enabled on this server");
    await expect(page.locator("#purge-url")).toHaveValue(OWN_URL.href);
    await page.getByRole("button", { name: "Purge URL" }).click();
    const result = page.getByTestId("purge-result");
    await expect(result).toBeVisible({ timeout: 10000 });
    // The module's answer carries its rewrite, optimizer_cache and cache_path fields: the line names the module's part.
    await expect(result).toHaveText(/Rewritten copy and rewrite results: cleared\.|its host is on another cache path/);
    await expect(result).not.toContainText("undefined");
  });

  test("the cache lookup answers for a URL of the console's own host", async ({ page }) => {
    // The page's lookup is on URL detail now; the module's answer is checked on the leaf itself.
    const reply = await page.request.get(`${BASE}cache?url=${encodeURIComponent(OWN_URL.href)}`);
    expect(reply.status()).toBe(200);
    const body = await reply.text();
    expect(body).not.toContain("belongs to another host");
    expect(body).toContain("cache_ok");
  });

  for (const foreign of FOREIGN_URLS) {
    test(`the cache lookup refuses a URL of another host or port (${new URL(foreign).host})`, async ({ page }) => {
      // Refused before any cache is read.
      const reply = await page.request.get(`${BASE}cache?url=${encodeURIComponent(foreign)}`);
      expect(reply.status()).toBe(403);
      const body = await reply.text();
      expect(body).toContain("URL belongs to another host; use that host's console");
      expect(body).not.toContain("cache_ok");
    });
  }

  test("no JavaScript errors across the three views", async ({ page }) => {
    const errors: string[] = [];
    page.on("pageerror", (err) => errors.push(err.message));
    await openCache(page);
    await expect(page.getByTestId("cache-answered-table")).toBeVisible({ timeout: 10000 });
    await tab(page, "Purge").click();
    await expect(page.getByTestId("purge-reach")).toBeVisible();
    await tab(page, "Storage").click();
    await expect(page.getByTestId("storage-table")).toBeVisible({ timeout: 10000 });
    await tab(page, "Summary").click();
    await expect(page.getByTestId("cache-answered-table")).toBeVisible({ timeout: 10000 });
    expect(errors).toEqual([]);
  });

  test("the view is kept in the address", async ({ page }) => {
    await openCache(page);
    await tab(page, "Storage").click();
    await expect(page).toHaveURL(/#\/caches\?view=storage$/);
    await tab(page, "Purge").click();
    await expect(page).toHaveURL(/#\/caches\?view=purge$/);
    await tab(page, "Summary").click();
    await expect(page).toHaveURL(/#\/caches$/);
  });
});

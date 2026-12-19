// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.

import { test, expect } from "@playwright/test";
import { LIVE_BASE } from "./support/live";

const BASE = LIVE_BASE;

// Helper: navigate to a hash route and wait for content to load.
async function navigateTo(page, hash: string) {
  await page.goto(`${BASE}${hash}`);
  // Wait for the "Loading…" text to disappear (or never appear).
  await expect(page.locator("main")).toBeVisible();
}

// ---------------------------------------------------------------------------
// App shell & navigation
// ---------------------------------------------------------------------------
test.describe("App shell", () => {
  test("loads and shows topbar with title", async ({ page }) => {
    await page.goto(BASE);
    // The chrome derives from the product facts: the product name in the
    // logo; a per-host console names its own host as the scope.
    await expect(page.locator(".topbar-logo")).toContainText("mod_pagespeed");
    await expect(page.getByTestId("console-scope")).not.toContainText("Whole server");
  });

  test("sidebar has all 11 nav items", async ({ page }) => {
    await page.goto(BASE);
    const items = page.locator(".nav-item");
    await expect(items).toHaveCount(11);
    const labels = await items.allTextContents();
    expect(labels).toEqual(["Overview", "Savings", "Logs", "Statistics", "Histograms", "Caches", "Configuration", "Rule packs", "Status", "Help and diagnostics", "About"]);
  });

  test("clicking nav items changes the hash", async ({ page }) => {
    await page.goto(BASE);
    await page.click('a.nav-item:has-text("Configuration")');
    await expect(page).toHaveURL(/.*#\/configuration/);
    await page.click('a.nav-item:has-text("Logs")');
    await expect(page).toHaveURL(/.*#\/logs/);
  });

  test("default route loads the overview", async ({ page }) => {
    await page.goto(BASE);
    await expect(page.getByRole("heading", { level: 1, name: "Overview" })).toBeVisible({
      timeout: 10000,
    });
  });

  test("no JavaScript errors on initial load", async ({ page }) => {
    const errors: string[] = [];
    page.on("pageerror", (err) => errors.push(err.message));
    await page.goto(BASE);
    await expect(page.getByRole("heading", { level: 1 })).toBeVisible({ timeout: 10000 });
    expect(errors).toEqual([]);
  });
});

// ---------------------------------------------------------------------------
// Statistics page
// ---------------------------------------------------------------------------
test.describe("Statistics page", () => {
  test("displays statistics table with data", async ({ page }) => {
    await navigateTo(page, "#/statistics");
    // Wait for the table to have rows.
    await expect(page.locator("table tbody tr").first()).toBeVisible({
      timeout: 10000,
    });
    const rowCount = await page.locator("table tbody tr").count();
    expect(rowCount).toBeGreaterThan(5);
  });

  test("search filters statistics", async ({ page }) => {
    await navigateTo(page, "#/statistics");
    const rows = page.locator("main tbody tr");
    await expect(rows.first()).toBeVisible({ timeout: 10000 });
    const before = await rows.count();
    await page.getByRole("searchbox", { name: "Search statistics" }).fill("cache_hits");
    await expect(async () => {
      const after = await rows.count();
      expect(after).toBeGreaterThan(0);
      expect(after).toBeLessThan(before);
    }).toPass({ timeout: 5000 });
  });

  test("column headers are clickable for sorting", async ({ page }) => {
    await navigateTo(page, "#/statistics");
    await expect(page.locator("table tbody tr").first()).toBeVisible({
      timeout: 10000,
    });
    // Click "Value" header to sort.
    const valueHeader = page.locator("main table").first().locator("thead th").nth(1);
    await expect(valueHeader).toHaveAttribute("aria-sort", "none");
    await valueHeader.getByRole("button").click();
    await expect(valueHeader).not.toHaveAttribute("aria-sort", "none");
    await expect(page.locator("main tbody tr").first()).toBeVisible();
  });
});

// ---------------------------------------------------------------------------
// Configuration page
// ---------------------------------------------------------------------------
test.describe("Configuration page", () => {
  test("displays config text", async ({ page }) => {
    await navigateTo(page, "#/configuration");
    const pre = page.getByTestId("config-text");
    await expect(pre).toBeVisible({ timeout: 10000 });
    const text = await pre.textContent();
    expect(text).toContain("Version");
    expect(text).toContain("Filters");
  });

  test("has a Copy text button", async ({ page }) => {
    await navigateTo(page, "#/configuration");
    await expect(page.getByTestId("config-copy")).toBeVisible();
  });
});

// ---------------------------------------------------------------------------
// Histograms page
// ---------------------------------------------------------------------------
test.describe("Histograms page", () => {
  test("loads without errors", async ({ page }) => {
    const errors: string[] = [];
    page.on("pageerror", (err) => errors.push(err.message));
    await navigateTo(page, "#/histograms");
    await expect(page.getByRole("heading", { level: 1 })).toBeVisible({ timeout: 10000 });
    expect(errors).toEqual([]);
  });

  test("shows histogram content or empty message", async ({ page }) => {
    await navigateTo(page, "#/histograms");
    // Either a histogram table, or a message that there are none.
    const table = page.locator("table.histogram-table");
    const empty = page.getByText(/No histogram/);
    await expect(table.or(empty).first()).toBeVisible({ timeout: 10000 });
  });

  test("has auto-refresh controls", async ({ page }) => {
    await navigateTo(page, "#/histograms");
    await expect(page.getByRole("button", { name: /^Auto-refresh · \d+ s$/ })).toHaveAttribute("aria-pressed", "true");
    await expect(page.getByRole("button", { name: "Refresh", exact: true })).toBeVisible();
  });
});

// ---------------------------------------------------------------------------
// Caches page
// ---------------------------------------------------------------------------
test.describe("Caches page", () => {
  test("shows the cache views", async ({ page }) => {
    await navigateTo(page, "#/caches");
    const tabs = page.getByRole("tablist", { name: "Cache views" }).getByRole("tab");
    await expect(tabs.first()).toBeVisible({ timeout: 10000 });
    // The purge views appear only where purging is enabled.
    const names = await tabs.allTextContents();
    expect(names.slice(0, 2)).toEqual(["Cache structure", "Cache lookup"]);
    expect([2, 4]).toContain(names.length);
  });

  test("Cache Structure tab shows cache info", async ({ page }) => {
    await navigateTo(page, "#/caches");
    await expect(page.getByRole("heading", { name: "HTTP cache" })).toBeVisible({ timeout: 10000 });
  });

  test("Cache Lookup tab has URL input", async ({ page }) => {
    await navigateTo(page, "#/caches");
    await page.getByRole("tab", { name: "Cache lookup" }).click();
    await expect(page.locator("#lookup-url")).toBeVisible();
    await expect(page.getByRole("button", { name: "Look up", exact: true })).toBeVisible();
  });

  test("Purge tab has URL input and Purge entire cache button", async ({ page }) => {
    await navigateTo(page, "#/caches");
    const purge = page.getByRole("tab", { name: "Purge", exact: true });
    await expect(page.getByRole("tab", { name: "Cache structure" })).toBeVisible({ timeout: 10000 });
    // Purging is off by default: the page then says how to turn it on and
    // offers no purge view.
    test.skip((await purge.count()) === 0, "purging is not enabled on this server");
    await purge.click();
    await expect(page.getByRole("button", { name: "Purge URL" })).toBeVisible();
    await expect(page.getByRole("button", { name: "Purge entire cache" })).toBeVisible();
  });
});

// ---------------------------------------------------------------------------
// Console page
// ---------------------------------------------------------------------------
test.describe("Console page", () => {
  test("loads without errors", async ({ page }) => {
    const errors: string[] = [];
    page.on("pageerror", (err) => errors.push(err.message));
    await navigateTo(page, "#/console");
    await expect(page.getByRole("heading", { level: 1 })).toBeVisible({ timeout: 10000 });
    expect(errors).toEqual([]);
  });

  test("has time range controls", async ({ page }) => {
    await navigateTo(page, "#/console");
    await expect(page.locator("select, button >> text=Refresh")).toBeVisible({
      timeout: 5000,
    });
  });
});

// ---------------------------------------------------------------------------
// Messages page
// ---------------------------------------------------------------------------
test.describe("Messages page", () => {
  test("shows messages with severity filters", async ({ page }) => {
    // Warning and above is the default; a fresh server may have logged only
    // Info lines, so include Info before expecting a row.
    await navigateTo(page, "#/logs?level=info");
    // Wait for messages to load.
    await expect(page.getByRole("heading", { level: 1 })).toBeVisible({ timeout: 10000 });
    // Should have filter checkboxes.
    await expect(page.locator('input[type="checkbox"]').first()).toBeVisible();
    // Should have at least one message row (startup messages).
    const rows = page.locator(".log-row");
    await expect(rows.first()).toBeVisible({ timeout: 10000 });
    const count = await rows.count();
    expect(count).toBeGreaterThan(0);
  });

  test("severity filter labels show counts", async ({ page }) => {
    await navigateTo(page, "#/logs");
    await expect(page.getByRole("heading", { level: 1 })).toBeVisible({ timeout: 10000 });
    // Should show "Info (N)" in one of the filter badges.
    const infoFilter = page.locator("text=/info \\(\\d+\\)/");
    await expect(infoFilter).toBeVisible({ timeout: 5000 });
  });

  test("auto-refresh toggle works", async ({ page }) => {
    await navigateTo(page, "#/logs");
    const toggle = page.getByRole("button", { name: /^Auto-refresh · \d+ s$/ });
    await expect(toggle).toHaveAttribute("aria-pressed", "true");
    await toggle.click();
    await expect(toggle).toHaveAttribute("aria-pressed", "false");
    await toggle.click();
    await expect(toggle).toHaveAttribute("aria-pressed", "true");
    await expect(page.getByRole("button", { name: "Refresh", exact: true })).toBeVisible();
  });
});

// ---------------------------------------------------------------------------
// Graphs page
// ---------------------------------------------------------------------------
test.describe("Graphs page", () => {
  test("loads without errors", async ({ page }) => {
    const errors: string[] = [];
    page.on("pageerror", (err) => errors.push(err.message));
    await navigateTo(page, "#/graphs");
    await expect(page.getByRole("heading", { level: 1 })).toBeVisible({ timeout: 10000 });
    expect(errors).toEqual([]);
  });

  test("has time range selector", async ({ page }) => {
    await navigateTo(page, "#/graphs");
    await expect(page.locator("select").first()).toBeVisible({ timeout: 5000 });
  });
});

// ---------------------------------------------------------------------------
// Cross-page: no JS errors on any page
// ---------------------------------------------------------------------------
test("no JavaScript errors navigating through all pages", async ({ page }) => {
  const errors: string[] = [];
  page.on("pageerror", (err) => errors.push(`${err.message}`));

  const hashes = [
    "#/overview",
    "#/statistics",
    "#/configuration",
    "#/histograms",
    "#/caches",
    "#/console",
    "#/messages",
    "#/graphs",
    "#/daemon/status",
    "#/daemon/cache",
    "#/daemon/back-pressure",
    "#/support",
    "#/about",
  ];

  await page.goto(BASE);
  for (const hash of hashes) {
    await page.goto(`${BASE}${hash}`);
    await expect(page.getByRole("heading", { level: 1 })).toBeVisible({ timeout: 10000 });
  }

  if (errors.length > 0) {
    console.log("JS errors found:", errors);
  }
  expect(errors).toEqual([]);
});

// ---------------------------------------------------------------------------
// API smoke tests (via page context)
// ---------------------------------------------------------------------------
test.describe("API endpoints return valid JSON", () => {
  const endpoints = [
    { path: "stats_json", field: "variables" },
    { path: "config", field: "config" },
    { path: "histograms", field: "histograms" },
    { path: "cache", field: "caches" },
    { path: "message_history", field: "messages" },
  ];

  for (const ep of endpoints) {
    test(`${ep.path} returns JSON with "${ep.field}" field`, async ({
      request,
    }) => {
      const resp = await request.get(`${BASE}${ep.path}`);
      expect(resp.ok()).toBeTruthy();
      const contentType = resp.headers()["content-type"] ?? "";
      expect(contentType).toContain("application/json");
      const json = await resp.json();
      expect(json).toHaveProperty(ep.field);
    });
  }
});

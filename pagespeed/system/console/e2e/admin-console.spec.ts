// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.

import { test, expect } from "@playwright/test";
import { LIVE_BASE } from "./support/live";

const BASE = LIVE_BASE;

/** The page heading is shown and nothing is still loading: the first answers have rendered. */
async function settled(page) {
  await expect(page.getByRole("heading", { level: 1 })).toBeVisible({ timeout: 10000 });
  await expect(page.locator("main .loading")).toHaveCount(0, { timeout: 15000 });
}

// Helper: navigate to a hash route and wait for content to load.
async function navigateTo(page, hash: string) {
  await page.goto(`${BASE}${hash}`);
  await settled(page);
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

  test("sidebar has all 13 nav items", async ({ page }) => {
    await page.goto(BASE);
    const items = page.locator(".nav-item");
    await expect(items).toHaveCount(13);
    // The link's own text: Overview's findings count, which can arrive at
    // any poll, is a child element and not part of the label.
    const labels = await items.evaluateAll((els) =>
      els.map((el) =>
        Array.from(el.childNodes)
          .filter((n) => n.nodeType === Node.TEXT_NODE)
          .map((n) => n.textContent ?? "")
          .join("")
          .trim(),
      ),
    );
    expect(labels).toEqual([
      "Overview", "Savings", "Graphs", "Cache", "HTML cache", "Logs", "Optimizer",
      "Statistics", "Histograms", "Configuration", "Rule packs", "Help and diagnostics", "About",
    ]);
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
    await settled(page);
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
    await page.getByRole("searchbox", { name: "Search counters" }).fill("cache_hits");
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
// Cache page
// ---------------------------------------------------------------------------
test.describe("Cache page", () => {
  test("shows the cache views", async ({ page }) => {
    await navigateTo(page, "#/caches");
    const tabs = page.getByRole("tablist", { name: "Cache views" }).getByRole("tab");
    await expect(tabs.first()).toBeVisible({ timeout: 10000 });
    await expect(tabs).toHaveText(["Summary", "Purge", "Storage"]);
  });

  test("Storage shows cache info", async ({ page }) => {
    await navigateTo(page, "#/caches?view=storage");
    await expect(page.getByTestId("cache-storage")).toBeVisible({ timeout: 10000 });
  });

  test("Purge has URL input, or says how to turn purging on", async ({ page }) => {
    await navigateTo(page, "#/caches?view=purge");
    // The form is drawn only once the page knows whether purging is on: read the settled badge first.
    const badge = page.getByTestId("purge-state");
    await expect(badge).toHaveText(/^Purging (on|off)$/, { timeout: 10000 });
    await expect(page.getByTestId("purge-reach")).toBeVisible({ timeout: 10000 });
    // Purging is off by default: the page then says how to turn it on.
    if ((await badge.textContent())?.trim() !== "Purging on") {
      await expect(page.getByTestId("purge-disabled-note")).toBeVisible();
      await expect(page.getByRole("button", { name: "Purge URL" })).toHaveCount(0);
      return;
    }
    await expect(page.getByRole("button", { name: "Purge URL" })).toBeVisible();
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
    "#/savings",
    "#/graphs",
    "#/urls",
    "#/caches",
    "#/html-cache",
    "#/logs",
    "#/statistics",
    "#/histograms",
    "#/configuration",
    "#/rule-packs",
    "#/optimizer",
    "#/support",
    "#/about",
  ];

  await page.goto(BASE);
  for (const hash of hashes) {
    await page.goto(`${BASE}${hash}`);
    await settled(page);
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

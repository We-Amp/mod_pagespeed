// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.

import { test, expect } from "@playwright/test";
import { LIVE_BASE } from "./support/live";

// Use the Vite dev server (which proxies API calls to the real backend)
// so that we test the latest source. The dev server must be running.
// Override with the CONSOLE_LIVE_URL env var if needed.
const BASE = LIVE_BASE;

// Helper: navigate to a hash route and wait for content to load.
async function navigateTo(page: import("@playwright/test").Page, hash: string) {
  await page.goto(`${BASE}${hash}`);
  await expect(page.getByRole("heading", { level: 1 })).toBeVisible({ timeout: 10000 });
}

// ---------------------------------------------------------------------------
// Histograms page
// ---------------------------------------------------------------------------
test.describe("Histograms page", () => {
  test("renders a proper data table, not raw HTML or JSON", async ({
    page,
  }) => {
    await navigateTo(page, "#/histograms");
    await expect(page.getByRole("heading", { level: 1 })).toBeVisible({ timeout: 10000 });

    // Should have a structured table with histogram data.
    const table = page.locator("table#histograms-timings-table");
    await expect(table).toBeVisible({ timeout: 10000 });

    // Table should have header columns.
    const headers = table.locator("thead th");
    await expect(headers.first()).toBeVisible();
    const headerTexts = await headers.allTextContents();
    expect(headerTexts).toContain("What is timed");
    expect(headerTexts).toContain("Samples");
    expect(headerTexts).toContain("p50");

    // Table should have at least one data row.
    const rows = table.locator("tbody tr.summary-row");
    const rowCount = await rows.count();
    expect(rowCount).toBeGreaterThan(0);
  });

  test("does not show raw HTML tags or script code", async ({ page }) => {
    await navigateTo(page, "#/histograms");
    await expect(page.getByRole("heading", { level: 1 })).toBeVisible({ timeout: 10000 });

    const pageText = await page.locator(".page").textContent();
    expect(pageText).toBeDefined();

    // No raw HTML tags like <hr/>, <em>, <td>, <script>, etc.
    expect(pageText).not.toMatch(/<hr\s*\/?>/i);
    expect(pageText).not.toMatch(/<em>/i);
    expect(pageText).not.toMatch(/<\/td>/i);
    expect(pageText).not.toMatch(/<script>/i);
    expect(pageText).not.toMatch(/<div\s/i);

    // No embedded JavaScript from the backend.
    expect(pageText).not.toContain("function setHistogram");
    expect(pageText).not.toContain("var currentHistogram");
    expect(pageText).not.toContain("document.getElementById");
  });

  test("histogram values are properly separated in columns", async ({
    page,
  }) => {
    await navigateTo(page, "#/histograms");
    await expect(page.getByRole("heading", { level: 1 })).toBeVisible({ timeout: 10000 });

    const table = page.locator("table#histograms-timings-table");
    await expect(table).toBeVisible({ timeout: 10000 });

    // Get the first data row's cells and verify they contain individual values.
    const firstRow = table.locator("tbody tr.summary-row").first();
    const cells = firstRow.locator("td");
    const cellCount = await cells.count();

    // Five cells after the name: samples, the distribution, p50, p90, p99.
    expect(cellCount).toBe(5);

    // The samples cell is a clean number, and the distribution a strip.
    const countText = await cells.nth(0).textContent();
    expect(countText?.trim()).toMatch(/^[\d,]+$/);
    await expect(cells.nth(1).locator('[data-chart="strip"]')).toBeVisible();
  });

  test("clicking a histogram row shows its bucket detail", async ({
    page,
  }) => {
    await navigateTo(page, "#/histograms");
    await expect(page.getByRole("heading", { level: 1 })).toBeVisible({ timeout: 10000 });

    const table = page.locator("table#histograms-timings-table");
    await expect(table).toBeVisible({ timeout: 10000 });

    // Click the first row.
    await table.locator("tbody tr.summary-row").first().click();
    await expect(page.getByRole("heading", { level: 1 })).toBeVisible({ timeout: 10000 });

    // A detail section should appear, with its distribution drawn large.
    const detail = page.getByTestId("histogram-detail");
    await expect(detail).toBeVisible({ timeout: 5000 });
    await expect(detail.locator('[data-chart="strip"]')).toBeVisible();

    // Its buckets as a table, in ranges.
    await detail.getByText("Buckets as a table").click();
    const bucketRows = detail.locator("table.buckets-table tbody tr");
    const bucketCount = await bucketRows.count();
    expect(bucketCount).toBeGreaterThan(0);
  });

  test("search filter narrows histogram rows", async ({ page }) => {
    await navigateTo(page, "#/histograms");
    await expect(page.getByRole("heading", { level: 1 })).toBeVisible({ timeout: 10000 });

    const table = page.locator("table#histograms-timings-table");
    await expect(table).toBeVisible({ timeout: 10000 });

    const totalBefore = await table.locator("tbody tr.summary-row").count();

    // Type a filter that should match only some histograms.
    await page.getByLabel("Filter histograms by name").fill("Rewrite");

    await expect(async () => {
      const totalAfter = await table.locator("tbody tr.summary-row").count();
      expect(totalAfter).toBeGreaterThan(0);
      expect(totalAfter).toBeLessThan(totalBefore);
    }).toPass({ timeout: 5000 });

    // The visible row should contain "Rewrite" in its name.
    await expect(table.locator("tbody tr.summary-row").first().getByRole("button")).toContainText(/rewrite/i);
  });

  test("auto-refresh controls work", async ({ page }) => {
    await navigateTo(page, "#/histograms");
    const toggle = page.getByRole("button", { name: /^Auto-refresh · \d+ s$/ });
    await expect(toggle).toHaveAttribute("aria-pressed", "true");
    await toggle.click();
    await expect(toggle).toHaveAttribute("aria-pressed", "false");
    await toggle.click();
    await expect(toggle).toHaveAttribute("aria-pressed", "true");
    await expect(page.getByRole("button", { name: "Refresh", exact: true })).toBeVisible();
  });

  test("no JavaScript errors on histogram page", async ({ page }) => {
    const errors: string[] = [];
    page.on("pageerror", (err) => errors.push(err.message));

    await navigateTo(page, "#/histograms");
    await expect(page.getByRole("heading", { level: 1 })).toBeVisible({ timeout: 10000 });

    expect(errors).toEqual([]);
  });
});

// ---------------------------------------------------------------------------
// Configuration page
// ---------------------------------------------------------------------------
test.describe("Configuration page", () => {
  test("displays clean config text", async ({ page }) => {
    await navigateTo(page, "#/configuration");
    await expect(page.getByRole("heading", { level: 1 })).toBeVisible({ timeout: 10000 });

    const pre = page.getByTestId("config-text");
    await expect(pre).toBeVisible({ timeout: 10000 });

    const text = await pre.textContent();
    expect(text).toBeDefined();
    expect(text!.length).toBeGreaterThan(50);

    // Should contain expected config sections.
    expect(text).toContain("Version");
    expect(text).toContain("Filters");
    expect(text).toContain("Options");
  });

  test("config text has no raw HTML tags", async ({ page }) => {
    await navigateTo(page, "#/configuration");
    await expect(page.getByRole("heading", { level: 1 })).toBeVisible({ timeout: 10000 });

    const pre = page.getByTestId("config-text");
    await expect(pre).toBeVisible({ timeout: 10000 });

    const text = await pre.textContent();
    expect(text).not.toMatch(/<hr\s*\/?>/i);
    expect(text).not.toMatch(/<em>/i);
    expect(text).not.toMatch(/<\/em>/i);
    expect(text).not.toMatch(/<br\s*\/?>/i);
    expect(text).not.toMatch(/<[a-z][^>]*>/i);
  });

  test("Refresh button reloads config", async ({ page }) => {
    await navigateTo(page, "#/configuration");

    const refreshBtn = page.getByRole("button", { name: "Refresh", exact: true });
    await expect(refreshBtn).toBeVisible({ timeout: 5000 });

    // Click Refresh and verify the config is still displayed.
    await refreshBtn.click();

    const pre = page.getByTestId("config-text");
    await expect(pre).toBeVisible({ timeout: 10000 });
    const text = await pre.textContent();
    expect(text).toContain("Version");
  });

  test("no JavaScript errors on config page", async ({ page }) => {
    const errors: string[] = [];
    page.on("pageerror", (err) => errors.push(err.message));

    await navigateTo(page, "#/configuration");
    await expect(page.getByRole("heading", { level: 1 })).toBeVisible({ timeout: 10000 });

    expect(errors).toEqual([]);
  });
});

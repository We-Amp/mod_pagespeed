// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.

import { test, expect, type Page } from "@playwright/test";
import { LIVE_BASE } from "./support/live";

const BASE = LIVE_BASE;

// The statistics are grouped: one table per group, each with a Name and a
// Value column (plus optional Description and delta columns).
const ROWS = "main tbody tr";

async function navigateToStats(page: Page) {
  await page.goto(`${BASE}#/statistics`);
  await expect(page.getByRole("heading", { level: 1, name: "Statistics" })).toBeVisible({ timeout: 10000 });
  await expect(page.locator(ROWS).first()).toBeVisible({ timeout: 10000 });
}

const search = (page: Page) => page.getByRole("searchbox", { name: "Search statistics" });

test.describe("Statistics page - detailed checks", () => {
  test("table structure", async ({ page }) => {
    await navigateToStats(page);

    const headers = page.locator("main table").first().locator("thead th");
    await expect(headers.first()).toContainText("Name");
    await expect(headers.nth(1)).toContainText("Value");

    // A row is a name (a row header) and a value.
    const firstRow = page.locator(ROWS).first();
    await expect(firstRow.locator("th.name-cell")).not.toHaveText("");
    const valueText = (await firstRow.locator("td.value-cell").textContent()) ?? "";
    expect(valueText).not.toMatch(/\[object|undefined|null|[{]/);
  });

  test("all values display as numbers, not objects", async ({ page }) => {
    await navigateToStats(page);

    const valueCells = page.locator("td.value-cell");
    const count = await valueCells.count();
    expect(count).toBeGreaterThan(10);

    for (let i = 0; i < Math.min(count, 50); i++) {
      const text = ((await valueCells.nth(i).textContent()) ?? "").trim();
      expect(text).not.toContain("[object");
      expect(text).not.toContain("{");
      expect(text).toMatch(/^-?[\d,]+(\.\d+)?$/);
    }
  });

  test("search filtering works correctly", async ({ page }) => {
    await navigateToStats(page);
    const total = await page.locator(ROWS).count();
    expect(total).toBeGreaterThan(10);

    await search(page).fill("cache_hits");
    await expect(async () => {
      const after = await page.locator(ROWS).count();
      expect(after).toBeGreaterThan(0);
      expect(after).toBeLessThan(total);
    }).toPass({ timeout: 5000 });

    // Every visible name or description matches.
    const rows = page.locator(ROWS);
    const shown = await rows.count();
    for (let i = 0; i < shown; i++) {
      const name = ((await rows.nth(i).locator("th.name-cell").textContent()) ?? "").toLowerCase();
      expect(name.replace(/\s+/g, "")).toContain("cache_hits");
    }
    await expect(page.getByText(`${shown} of`)).toBeVisible();

    // Clearing the search restores the rows.
    await search(page).fill("");
    await expect(page.locator(ROWS)).toHaveCount(total);
  });

  test("search with no results shows an empty message", async ({ page }) => {
    await navigateToStats(page);
    await search(page).fill("zzzznonexistent_stat_name_xyzzy");
    await expect(page.getByText("No matching variables found.")).toBeVisible();
    await expect(page.locator(ROWS)).toHaveCount(0);
  });

  test("no visual glitches - overlapping text or broken layout", async ({ page }) => {
    await navigateToStats(page);

    const frame = page.locator("main .table-frame").first();
    const box = await frame.boundingBox();
    expect(box).not.toBeNull();
    expect(box!.width).toBeGreaterThan(200);
    expect(box!.height).toBeGreaterThan(50);

    // The header row sits above the first data row of its table.
    const table = page.locator("main table").first();
    const headerBox = await table.locator("thead").boundingBox();
    const firstRowBox = await table.locator("tbody tr").first().boundingBox();
    expect(headerBox).not.toBeNull();
    expect(firstRowBox).not.toBeNull();
    expect(headerBox!.y + headerBox!.height).toBeLessThanOrEqual(firstRowBox!.y + 2);

    // The search box does not overlap the first table.
    const searchBox = await search(page).boundingBox();
    expect(searchBox).not.toBeNull();
    expect(searchBox!.y + searchBox!.height).toBeLessThanOrEqual(box!.y + 2);

    // No horizontal scrollbar on the page.
    const bodyScrollWidth = await page.evaluate(() => document.body.scrollWidth);
    const viewportWidth = await page.evaluate(() => window.innerWidth);
    expect(bodyScrollWidth).toBeLessThanOrEqual(viewportWidth + 20);
  });

  test("sorting by value works", async ({ page }) => {
    await navigateToStats(page);

    // Sorting is per group: use the first table and its Value header.
    const table = page.locator("main table").first();
    const values = async () =>
      (await table.locator("td.value-cell").allTextContents()).map((t) => Number.parseFloat(t.replace(/,/g, "")));
    const valueHeader = table.getByRole("button", { name: /^Value/ });

    await valueHeader.click();
    const first = await values();
    expect(first.length).toBeGreaterThan(1);
    const ascending = [...first].sort((a, b) => a - b);
    const descending = [...first].sort((a, b) => b - a);
    // One click sorts one way, a second click the other way.
    const firstIsAscending = first.every((v, i) => v === ascending[i]);
    const firstIsDescending = first.every((v, i) => v === descending[i]);
    expect(firstIsAscending || firstIsDescending).toBe(true);

    await valueHeader.click();
    const second = await values();
    expect(second).toEqual(firstIsAscending ? descending : ascending);
  });

  test("no JavaScript errors on statistics page", async ({ page }) => {
    const errors: string[] = [];
    page.on("pageerror", (err) => errors.push(err.message));

    await navigateToStats(page);
    await expect(page.getByRole("heading", { level: 1 })).toBeVisible({ timeout: 10000 });

    expect(errors).toEqual([]);
  });
});

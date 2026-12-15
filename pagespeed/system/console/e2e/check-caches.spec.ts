// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.

import { test, expect, type Page } from "@playwright/test";
import { LIVE_BASE } from "./support/live";

const BASE = LIVE_BASE;

async function navigateToCaches(page: Page) {
  await page.goto(`${BASE}#/caches`);
  await expect(page.getByRole("heading", { level: 1, name: "Caches" })).toBeVisible({ timeout: 10000 });
  await expect(page.getByRole("tab", { name: "Cache structure" })).toBeVisible({ timeout: 10000 });
}

function tab(page: Page, label: string) {
  return page.getByRole("tab", { name: label, exact: true });
}

// The purge views are offered only where the server has purging enabled.
async function purgeEnabled(page: Page): Promise<boolean> {
  return (await tab(page, "Purge").count()) > 0;
}

test.describe("Caches page", () => {
  test("Cache structure tab displays the cache hierarchy", async ({ page }) => {
    await navigateToCaches(page);
    await expect(tab(page, "Cache structure")).toHaveAttribute("aria-selected", "true");

    const panel = page.getByRole("tabpanel");
    await expect(panel.getByRole("heading", { name: "HTTP cache" })).toBeVisible({ timeout: 10000 });
    await expect(panel.getByRole("heading", { name: "Metadata cache", exact: true })).toBeVisible();
    await expect(panel.getByRole("heading", { name: "Property cache", exact: true })).toBeVisible();

    // The panel is words, not raw JSON or a stringified object.
    const content = (await panel.textContent()) ?? "";
    expect(content).not.toContain("[object Object]");
    expect(content).not.toContain('"caches"');
    expect(content).not.toContain("undefined");
    expect(content).toContain("Cyclone");
  });

  test("Cache structure shows no empty state when data is present", async ({ page }) => {
    await navigateToCaches(page);
    await expect(page.getByRole("heading", { name: "HTTP cache" })).toBeVisible({ timeout: 10000 });
    await expect(page.getByText("No cache structure data available")).toHaveCount(0);
  });

  test("Cache lookup tab has form controls", async ({ page }) => {
    await navigateToCaches(page);
    await tab(page, "Cache lookup").click();

    const input = page.locator("#lookup-url");
    await expect(input).toBeVisible();
    await expect(input).toHaveAttribute("type", "text");

    const button = page.getByRole("button", { name: "Lookup", exact: true });
    await expect(button).toBeVisible();
    // The button is disabled while the input is empty and enabled once it has a URL.
    await expect(button).toBeDisabled();
    await input.fill("http://example.com/test.jpg");
    await expect(button).toBeEnabled();
  });

  test("Cache lookup performs a lookup and displays results", async ({ page }) => {
    await navigateToCaches(page);
    await tab(page, "Cache lookup").click();
    await page.locator("#lookup-url").fill("http://example.com/test.jpg");
    await page.getByRole("button", { name: "Lookup", exact: true }).click();

    const result = page.locator(".result-box");
    await expect(result).toBeVisible({ timeout: 10000 });
    const text = (await result.textContent()) ?? "";
    expect(text).not.toContain("[object Object]");
    expect(text).toContain("example.com/test.jpg");
    await expect(result.locator(".result-pre")).toContainText("cache_ok");
  });

  test("Purge tab has proper form controls", async ({ page }) => {
    await navigateToCaches(page);
    test.skip(!(await purgeEnabled(page)), "purging is not enabled on this server");
    await tab(page, "Purge").click();

    const input = page.locator("#purge-url");
    await expect(input).toBeVisible();
    await expect(input).toHaveAttribute("type", "text");

    const purgeBtn = page.getByRole("button", { name: "Purge URL" });
    await expect(purgeBtn).toBeVisible();
    await expect(purgeBtn).toBeDisabled();
    await expect(page.getByRole("button", { name: /^Purge All/ })).toBeVisible();
    await expect(page.getByText("This invalidates the entire cache.")).toBeVisible();
  });

  test("Purge set tab loads", async ({ page }) => {
    await navigateToCaches(page);
    test.skip(!(await purgeEnabled(page)), "purging is not enabled on this server");
    await tab(page, "Purge set").click();

    await expect(page.getByRole("button", { name: "Refresh", exact: true }).last()).toBeVisible({ timeout: 10000 });
    await expect(page.getByText("Loading purge set...")).toHaveCount(0, { timeout: 10000 });

    const panel = page.getByRole("tabpanel");
    const text = (await panel.textContent()) ?? "";
    expect(text).not.toContain("[object Object]");
    expect(text).not.toContain('"caches"');
    expect(
      text.includes("Purge set is empty") || text.includes("Purged URL") || text.includes("Global invalidation"),
    ).toBe(true);
  });

  test("the purge views are offered only when purging is enabled", async ({ page }) => {
    await navigateToCaches(page);
    if (await purgeEnabled(page)) {
      await expect(page.getByTestId("purge-disabled-note")).toHaveCount(0);
      await expect(tab(page, "Purge set")).toBeVisible();
    } else {
      await expect(page.getByTestId("purge-disabled-note")).toContainText("EnableCachePurge");
      await expect(tab(page, "Purge set")).toHaveCount(0);
    }
  });

  test("no JavaScript errors on Caches page", async ({ page }) => {
    const errors: string[] = [];
    page.on("pageerror", (err) => errors.push(err.message));

    await navigateToCaches(page);
    await tab(page, "Cache lookup").click();
    await expect(page.locator("#lookup-url")).toBeVisible();
    if (await purgeEnabled(page)) {
      await tab(page, "Purge").click();
      await expect(page.locator("#purge-url")).toBeVisible();
      await tab(page, "Purge set").click();
      await expect(page.getByRole("button", { name: "Refresh", exact: true }).last()).toBeVisible();
    }
    await tab(page, "Cache structure").click();
    await expect(page.getByRole("heading", { name: "HTTP cache" })).toBeVisible();

    expect(errors).toEqual([]);
  });

  test("tab switching works correctly", async ({ page }) => {
    await navigateToCaches(page);
    await expect(tab(page, "Cache structure")).toHaveAttribute("aria-selected", "true");

    await tab(page, "Cache lookup").click();
    await expect(tab(page, "Cache lookup")).toHaveAttribute("aria-selected", "true");
    await expect(page.locator("#lookup-url")).toBeVisible();

    if (await purgeEnabled(page)) {
      await tab(page, "Purge").click();
      await expect(tab(page, "Purge")).toHaveAttribute("aria-selected", "true");
      await expect(page.locator("#purge-url")).toBeVisible();
      await tab(page, "Purge set").click();
      await expect(tab(page, "Purge set")).toHaveAttribute("aria-selected", "true");
    }

    await tab(page, "Cache structure").click();
    await expect(tab(page, "Cache structure")).toHaveAttribute("aria-selected", "true");
  });
});

// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.

import { expect, test } from "@playwright/test";
import * as F from "./support/fixtures";
import { mockAdmin, openConsole } from "./support/mock-admin";

test.use({ locale: "en-US", timezoneId: "UTC" });

test.describe("Cache views", () => {
  test("are a tablist with arrow-key navigation", async ({ page }) => {
    await mockAdmin(page, "pagespeed_admin", F.allReplies());
    await openConsole(page, "pagespeed_admin", "#/caches");
    const tabs = page.getByRole("tablist", { name: "Cache views" });
    await expect(tabs).toBeVisible();
    const structure = page.getByRole("tab", { name: "Summary" });
    const lookup = page.getByRole("tab", { name: "Purge" });
    await expect(structure).toHaveAttribute("aria-selected", "true");
    await expect(lookup).toHaveAttribute("aria-selected", "false");
    await expect(lookup).toHaveAttribute("tabindex", "-1");
    await structure.focus();
    await page.keyboard.press("ArrowRight");
    await expect(lookup).toHaveAttribute("aria-selected", "true");
    await expect(lookup).toBeFocused();
  });
});

test.describe("Configuration tabs", () => {
  test("the view switch is a tablist, not segmented buttons (per-host console)", async ({ page }) => {
    // The stock config fixture is empty; the tabs need real config text.
    await mockAdmin(page, "pagespeed_admin", { ...F.allReplies(), config: F.CONFIG_VHOST_WITH_TEXT });
    await openConsole(page, "pagespeed_admin", "#/configuration");
    const tabs = page.getByRole("tablist", { name: "Configuration view" });
    await expect(tabs).toBeVisible();
    const site = page.getByRole("tab", { name: "This host" });
    const effective = page.getByRole("tab", { name: "Effective" });
    await expect(site).toHaveAttribute("aria-selected", "true");
    await expect(page.getByRole("tabpanel", { name: "This host" })).toBeVisible();
    await site.focus();
    await page.keyboard.press("ArrowRight");
    await expect(effective).toHaveAttribute("aria-selected", "true");
    await expect(page.getByRole("tabpanel", { name: "Effective" })).toBeVisible();
  });

  test("the whole-server console names its first tab Whole server", async ({ page }) => {
    await mockAdmin(page, "pagespeed_global_admin", {
      ...F.allReplies(),
      config: F.ok({ ...(F.CONFIG_VHOST_WITH_TEXT.body as Record<string, unknown>), scope: "global", host: "" }),
    });
    await openConsole(page, "pagespeed_global_admin", "#/configuration");
    await expect(page.getByRole("tablist", { name: "Configuration view" }).getByRole("tab")).toHaveText([
      "Whole server",
      "Effective",
    ]);
    await expect(page.getByRole("tab", { name: "Whole server" })).toHaveAttribute("aria-selected", "true");
    await expect(page.getByRole("tabpanel", { name: "Whole server" })).toBeVisible();
  });
});

test.describe("Tab strips on the narrowest phones", () => {
  for (const [hash, name, width] of [
    ["#/optimizer", "Optimizer status views", 320],
    ["#/caches", "Cache views", 320],
    // Just past the narrowest phones the strip was a pixel too wide.
    ["#/optimizer", "Optimizer status views", 361],
    ["#/optimizer", "Optimizer status views", 370],
  ] as const) {
    test(`${hash}: every tab is whole inside the window at ${width} px`, async ({ page }) => {
      await page.setViewportSize({ width, height: 800 });
      await mockAdmin(page, "pagespeed_admin", F.allReplies());
      await openConsole(page, "pagespeed_admin", hash);
      const strip = page.getByRole("tablist").first();
      await expect(strip).toBeVisible();
      const cut = await strip.evaluate((el) => {
        const bad: string[] = [];
        if (el.scrollWidth > el.clientWidth) bad.push(`strip ${el.scrollWidth} > ${el.clientWidth}`);
        for (const tab of el.querySelectorAll<HTMLElement>('[role="tab"]')) {
          const r = tab.getBoundingClientRect();
          if (r.left < 0 || r.right > window.innerWidth) bad.push(`${tab.textContent}: ${r.left}-${r.right}`);
        }
        return bad;
      });
      expect(cut, name).toEqual([]);
    });
  }
});

test("a view the page does not have opens the default, and the address is put right", async ({ page }) => {
  await mockAdmin(page, "pagespeed_admin", F.allReplies());
  await openConsole(page, "pagespeed_admin", "#/caches?view=bogus");
  await expect(page.getByRole("tab", { name: "Summary" })).toHaveAttribute("aria-selected", "true");
  await expect.poll(() => page.evaluate(() => location.hash)).toBe("#/caches");
  await openConsole(page, "pagespeed_admin", "#/optimizer?section=bogus");
  await expect(page.getByRole("tab", { name: "Status" })).toHaveAttribute("aria-selected", "true");
  await expect.poll(() => page.evaluate(() => location.hash)).toBe("#/optimizer");
});

test("a section, source or level the page does not have is put right in the address", async ({ page }) => {
  await mockAdmin(page, "pagespeed_global_admin", { ...F.allReplies(), config: F.CONFIG_GLOBAL, stats_json: F.STATS_GLOBAL });
  const hash = () => page.evaluate(() => location.hash);
  await openConsole(page, "pagespeed_global_admin", "#/savings?section=bogus&reason=x");
  await expect(page.getByRole("heading", { level: 1, name: "Savings" })).toBeVisible();
  await expect.poll(hash).toBe("#/savings");
  // A known section stays.
  await openConsole(page, "pagespeed_global_admin", "#/savings?section=holding-back");
  await expect(page.getByRole("heading", { level: 1, name: "Savings" })).toBeVisible();
  expect(await hash()).toBe("#/savings?section=holding-back");
  // An unknown source shows both logs; an unknown level shows every level, and says so.
  await openConsole(page, "pagespeed_global_admin", "#/logs?source=bogus&level=loud");
  await expect(page.getByRole("heading", { level: 1, name: "Logs" })).toBeVisible();
  await expect.poll(hash).toBe("#/logs?level=debug");
  await expect(page.getByTestId("logs-filter-note")).toContainText("Showing debug entries and anything more severe.");
  // Known values stay as they are.
  await openConsole(page, "pagespeed_global_admin", "#/logs?source=module&level=error");
  await expect(page.getByRole("heading", { level: 1, name: "Logs" })).toBeVisible();
  expect(await hash()).toBe("#/logs?source=module&level=error");
});

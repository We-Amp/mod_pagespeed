// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.

// Small layout rules across pages: no box inside a box on a phone card,
// no label that reads as a button, no short table in a long empty card,
// and the phone's top bar names the connection state in words.
// Self-contained (support/mock-admin.ts); run after build.sh.

import { expect, test } from "@playwright/test";
import * as F from "./support/fixtures";
import { mockAdmin, openConsole } from "./support/mock-admin";

test.use({ locale: "en-US", timezoneId: "UTC" });

test.describe("on a phone", () => {
  test.use({ viewport: { width: 390, height: 844 } });

  test("the top bar says the connection state in words beside the dot", async ({ page }) => {
    await mockAdmin(page, "pagespeed_admin", F.allReplies());
    await openConsole(page, "pagespeed_admin", "#/");
    const word = page.getByTestId("connection-state");
    await expect(word).toHaveText("Connected");
    const box = (await word.boundingBox())!;
    expect(box.width).toBeGreaterThan(20);
    expect(await page.evaluate(() => document.scrollingElement!.scrollWidth <= document.scrollingElement!.clientWidth)).toBe(true);
  });

  test("a partial connection is one short word that keeps clear of the help button", async ({ page }) => {
    await mockAdmin(page, "pagespeed_admin", { ...F.allReplies(), config: F.CONFIG_VHOST, stats_json: () => ({ status: 500, body: { error: "boom" } }) });
    await openConsole(page, "pagespeed_admin", "#/statistics");
    await expect(page.getByTestId("connection-state-short")).toHaveText("Partial");
    await expect(page.getByTestId("connection-state-short")).toBeVisible();
    // A screen reader still hears the whole state.
    await expect(page.getByTestId("connection-state")).toHaveText("Partly connected: statistics not answering");
    const pill = (await page.getByTestId("connection-pill").boundingBox())!;
    const help = (await page.getByRole("button", { name: "Keyboard shortcuts" }).boundingBox())!;
    expect(pill.x + pill.width).toBeLessThanOrEqual(help.x);
  });

  test("Cache Summary: the card holds its row cards with no box between, and a row names its feature once", async ({ page }) => {
    await mockAdmin(page, "pagespeed_admin", F.allReplies());
    await openConsole(page, "pagespeed_admin", "#/caches");
    const table = page.getByTestId("cache-answered-table");
    await expect(table).toBeVisible();
    const frameBorder = await table.evaluate((t) => getComputedStyle(t.parentElement!).borderTopStyle);
    expect(frameBorder).toBe("none");
    const sentences = table.locator(".row-sentence");
    for (const sentence of await sentences.all()) {
      const name = (await sentence.locator("xpath=..").locator("a").first().textContent())!.trim();
      // The link above already names the feature: the visible sentence does not repeat it.
      const shown = await sentence.evaluate((el) => {
        const copy = el.cloneNode(true) as HTMLElement;
        copy.querySelectorAll(".visually-hidden").forEach((n) => n.remove());
        return copy.textContent!.trim();
      });
      expect(shown).not.toContain(name);
      // A screen reader still hears the name with the figure.
      await expect(sentence).toContainText(name);
    }
  });
});

test("the cache map's stores are plain labels, not pill-shaped like a button", async ({ page }) => {
  await mockAdmin(page, "pagespeed_admin", F.allReplies());
  await openConsole(page, "pagespeed_admin", "#/caches");
  const chips = page.getByTestId("cache-map-kept-in").locator(".chip");
  await expect(chips.first()).toBeVisible();
  for (const chip of await chips.all()) {
    const style = await chip.evaluate((el) => ({ border: getComputedStyle(el).borderTopStyle, weight: getComputedStyle(el).fontWeight }));
    expect(style).toEqual({ border: "none", weight: "400" });
  }
});

test("at desktop width a card of a few labelled values is as wide as its table", async ({ page }) => {
  await page.setViewportSize({ width: 1440, height: 900 });
  await mockAdmin(page, "pagespeed_admin", F.allReplies());
  await openConsole(page, "pagespeed_admin", "#/optimizer");
  const table = page.getByTestId("optimizer-load");
  await expect(table).toBeVisible();
  const widths = await table.evaluate((t) => ({ table: t.getBoundingClientRect().width, card: t.parentElement!.getBoundingClientRect().width }));
  // The card's padding aside, nothing but the table.
  expect(widths.card - widths.table).toBeLessThan(80);
});

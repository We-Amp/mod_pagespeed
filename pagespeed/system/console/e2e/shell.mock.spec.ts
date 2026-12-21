// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.

// The console shell: landmarks, grouped navigation, keyboard, focus,
// headings, announced errors. Self-contained (support/mock-admin.ts); run
// after build.sh.

import { expect, test, type Locator, type Page } from "@playwright/test";
import * as F from "./support/fixtures";
import { NETWORK_ERROR, mockAdmin, openConsole } from "./support/mock-admin";

test.use({ locale: "en-US", timezoneId: "UTC" });

const ROUTES = [
  "#/overview", "#/statistics", "#/configuration", "#/histograms", "#/caches", "#/console", "#/messages",
  "#/graphs", "#/optimizer", "#/support", "#/about",
];

async function ready(page: Page) {
  await expect(page.getByRole("heading", { level: 1 })).toBeVisible();
  await expect(page.locator("main .loading")).toHaveCount(0);
}

/** Tabs forward until `target` is the focused element, or gives up. */
async function tabTo(page: Page, target: Locator, max = 40): Promise<void> {
  for (let i = 0; i < max; i++) {
    if (await target.evaluate((el) => el === document.activeElement)) return;
    await page.keyboard.press("Tab");
  }
  await expect(target).toBeFocused();
}

/**
 * Some controls keep the default outline (a solid ring); the five
 * `.search-input`/`.form-input` rules trade it for a border-colour and
 * box-shadow change instead. Either counts as a visible focus indicator.
 */
async function expectVisibleFocus(target: Locator): Promise<void> {
  await expect(target).toBeFocused();
  const [outlineStyle, boxShadow] = await target.evaluate((el) => {
    const cs = getComputedStyle(el);
    return [cs.outlineStyle, cs.boxShadow];
  });
  expect(outlineStyle !== "none" || boxShadow !== "none", `outline-style: ${outlineStyle}; box-shadow: ${boxShadow}`).toBe(
    true,
  );
}

test.describe("Console shell", () => {
  test("has a banner, a labelled navigation and a main landmark", async ({ page }) => {
    await mockAdmin(page, "pagespeed_admin", F.allReplies());
    await openConsole(page, "pagespeed_admin", "#/statistics");
    await ready(page);
    await expect(page.getByRole("banner")).toBeVisible();
    await expect(page.getByRole("navigation", { name: "Console pages" })).toBeVisible();
    await expect(page.getByRole("main")).toBeVisible();
  });

  test("groups the navigation into module, optimizer and help pages, with Logs in the first group", async ({ page }) => {
    await mockAdmin(page, "pagespeed_admin", F.allReplies());
    await openConsole(page, "pagespeed_admin");
    const nav = page.getByRole("navigation", { name: "Console pages" });
    // Logs holds the module's messages too: it is not filed under the optimizer.
    await expect(nav.getByRole("list").first().getByRole("link")).toHaveText(["Overview", "Savings", "Graphs", "Cache", "HTML cache", "Logs"]);
    // The optimizer's one page stands without a heading of its own, named for what it is.
    await expect(nav.getByRole("list").nth(1).getByRole("link")).toHaveText(["Optimizer"]);
    await expect(nav.getByRole("list", { name: "Module" }).getByRole("link")).toHaveText([
      "Statistics", "Histograms", "Configuration", "Rule packs",
    ]);
    await expect(nav.getByRole("list", { name: "Help" }).getByRole("link")).toHaveText(["Help and diagnostics", "About"]);
    await expect(page.locator(".nav-item")).toHaveCount(13);
  });

  test("the whole-server console's navigation gains the URLs page", async ({ page }) => {
    await mockAdmin(page, "pagespeed_global_admin", {
      ...F.allReplies(),
      config: F.CONFIG_GLOBAL,
    });
    await openConsole(page, "pagespeed_global_admin");
    const nav = page.getByRole("navigation", { name: "Console pages" });
    await expect(nav.getByRole("list").first().getByRole("link")).toHaveText(["Overview", "Savings", "Graphs", "URLs", "Cache", "HTML cache", "Logs"]);
    await expect(nav.getByRole("list").nth(1).getByRole("link")).toHaveText(["Optimizer"]);
    await expect(page.locator(".nav-item")).toHaveCount(14);
  });

  test("Rule packs is a native console page, not a link to the server-rendered page", async ({ page }) => {
    await mockAdmin(page, "pagespeed_admin", F.allReplies());
    await openConsole(page, "pagespeed_admin");
    const entry = page.getByRole("navigation", { name: "Console pages" }).getByRole("link", { name: "Rule packs" });
    await expect(entry).toHaveAttribute("href", "#/rule-packs");
    await entry.click();
    await expect(page).toHaveURL(/#\/rule-packs$/);
    await expect(page.getByRole("heading", { level: 1, name: "Rule packs" })).toBeVisible();
    await expect(entry).toHaveAttribute("aria-current", "page");
  });

  test("marks the current page for assistive technology", async ({ page }) => {
    await mockAdmin(page, "pagespeed_admin", F.allReplies());
    await openConsole(page, "pagespeed_admin", "#/daemon/cache");
    await ready(page);
    await expect(page.getByRole("link", { name: "Optimizer", exact: true })).toHaveAttribute("aria-current", "page");
    await expect(page.locator('.nav-item[aria-current="page"]')).toHaveCount(1);
  });

  test("a per-host console has no URLs entry: a URL's detail page marks Overview, where it is opened from", async ({ page }) => {
    await mockAdmin(page, "pagespeed_admin", F.allReplies());
    await openConsole(page, "pagespeed_admin", "#/urls/detail?url=https%3A%2F%2Fwww.example.test%2F");
    await expect(page.getByRole("heading", { level: 1 })).toBeVisible();
    const nav = page.getByRole("navigation", { name: "Console pages" });
    await expect(nav.getByRole("link", { name: "URLs", exact: true })).toHaveCount(0);
    await expect(nav.getByRole("link", { name: "Overview", exact: true })).toHaveAttribute("aria-current", "page");
    await expect(page.locator('.nav-item[aria-current="page"]')).toHaveCount(1);
  });

  test("the group headings share one style", async ({ page }) => {
    await mockAdmin(page, "pagespeed_admin", F.allReplies());
    await openConsole(page, "pagespeed_admin", "#/overview");
    await ready(page);
    const styles = await page.locator(".nav-group-label").evaluateAll((els) =>
      els.map((el) => {
        const s = getComputedStyle(el);
        return `${s.fontWeight} ${s.textTransform} ${s.color} ${s.fontSize}`;
      }),
    );
    // The optimizer's pages are one entry, under no heading of their own.
    expect(styles).toHaveLength(2);
    expect(new Set(styles).size).toBe(1);
    await expect(page.getByTestId("nav-optimizer-off")).toHaveCount(0);
  });

  test("a server without an optimizer: the Optimizer entry says so; its page stays", async ({ page }) => {
    await mockAdmin(page, "pagespeed_admin", {
      ...F.allReplies(),
      "v1/daemon/health": F.NOT_CONFIGURED,
      "v1/daemon/stats": F.NOT_CONFIGURED,
    });
    await openConsole(page, "pagespeed_admin", "#/overview");
    await ready(page);
    const nav = page.getByRole("navigation", { name: "Console pages" });
    await expect(page.getByTestId("nav-optimizer-off")).toHaveText("not configured");
    await nav.getByRole("link", { name: "Optimizer", exact: true }).click();
    await expect(page.getByRole("heading", { level: 1 })).toBeVisible();
  });

  test("shortcut hints show only while the pointer or the focus is in the sidebar", async ({ page }) => {
    await mockAdmin(page, "pagespeed_admin", F.allReplies());
    await openConsole(page, "pagespeed_admin", "#/overview");
    await ready(page);
    const hint = page.locator(".nav-row", { has: page.getByRole("link", { name: "Statistics", exact: true }) }).locator(".nav-key");
    await page.mouse.move(1000, 600);
    await expect(hint).toBeHidden();
    await page.getByRole("link", { name: "Statistics", exact: true }).hover();
    await expect(hint).toBeVisible();
    // At the labels' own secondary colour: no dimmed third text tier.
    const [hintColour, labelColour] = await page.evaluate(() => [
      getComputedStyle(document.querySelector(".nav-key")!).color,
      getComputedStyle(document.querySelector(".nav-group-label")!).color,
    ]);
    expect(hintColour).toBe(labelColour);
    expect(await hint.evaluate((el) => getComputedStyle(el).opacity)).toBe("1");
    await page.mouse.move(1000, 600);
    await expect(hint).toBeHidden();
    await page.getByRole("link", { name: "Statistics", exact: true }).focus();
    await expect(hint).toBeVisible();
  });

  test("each entry names its shortcut beside it; the link's name is the page's", async ({ page }) => {
    await mockAdmin(page, "pagespeed_admin", F.allReplies());
    await openConsole(page, "pagespeed_admin", "#/overview");
    const hintOf = (name: string) =>
      page.locator(".nav-row", { has: page.getByRole("link", { name, exact: true }) }).locator(".nav-key");
    const statistics = page.getByRole("link", { name: "Statistics", exact: true });
    await expect(statistics).toBeVisible();
    await expect(hintOf("Statistics")).toHaveText("g s");
    await expect(hintOf("Optimizer")).toHaveText("g d");
    await expect(hintOf("Rule packs")).toHaveText("g p");
    await expect(hintOf("Help and diagnostics")).toHaveCount(0);
    // aria-keyshortcuts cannot express a two-key sequence ("g s" would
    // announce two single keys): the dialog is where the keys are explained.
    await expect(page.locator(".nav-item[aria-keyshortcuts]")).toHaveCount(0);
  });

  test("Graphs and the HTML cache have sidebar entries of their own, each marked alone", async ({ page }) => {
    await mockAdmin(page, "pagespeed_admin", F.allReplies());
    await openConsole(page, "pagespeed_admin", "#/graphs");
    await expect(page.getByRole("heading", { level: 1, name: "Graphs" })).toBeVisible();
    await expect(page.getByTestId("nav-graphs")).toHaveAttribute("aria-current", "page");
    await expect(page.locator('.nav-item[aria-current="page"]')).toHaveCount(1);
    // No second set of tabs between Graphs and Statistics: both are in the sidebar.
    await expect(page.getByRole("navigation", { name: "Statistics views" })).toHaveCount(0);
    await page.getByTestId("nav-html-cache").click();
    await expect(page).toHaveURL(/#\/html-cache$/);
    await expect(page.getByRole("heading", { level: 1, name: "HTML cache (experimental)" })).toBeVisible();
    await expect(page.getByTestId("nav-html-cache")).toHaveAttribute("aria-current", "page");
    await expect(page.locator('.nav-item[aria-current="page"]')).toHaveCount(1);
  });

  test("phone: the drawer lists the same pages, without the shortcut hints", async ({ page }) => {
    await page.setViewportSize({ width: 390, height: 844 });
    await mockAdmin(page, "pagespeed_global_admin", { ...F.allReplies(), config: F.CONFIG_GLOBAL });
    await openConsole(page, "pagespeed_global_admin", "#/overview");
    await page.getByRole("button", { name: "Toggle menu" }).click();
    await expect(page.locator(".nav-item")).toHaveCount(14);
    await expect(page.locator(".nav-key").first()).toBeHidden();
  });

  test("the keyboard reaches the navigation; the new page's heading gets focus and names the tab", async ({ page }) => {
    await mockAdmin(page, "pagespeed_admin", F.allReplies());
    await openConsole(page, "pagespeed_admin", "#/statistics");
    await ready(page);
    await page.getByRole("link", { name: "Logs", exact: true }).focus();
    await page.keyboard.press("Enter");
    await expect(page).toHaveURL(/#\/logs$/);
    await expect(page.getByRole("heading", { level: 1, name: "Logs" })).toBeFocused();
    await expect(page).toHaveTitle("Logs — mod_pagespeed admin console");
  });

  test("focus is visible when moving through the page with the keyboard", async ({ page }) => {
    await mockAdmin(page, "pagespeed_admin", F.allReplies());
    await openConsole(page, "pagespeed_admin", "#/statistics");
    await ready(page);
    const overview = page.getByRole("link", { name: "Overview", exact: true });
    for (let i = 0; i < 10; i++) {
      await page.keyboard.press("Tab");
      if (await overview.evaluate((el) => el === document.activeElement)) break;
    }
    await expect(overview).toBeFocused();
    await expect(overview).toHaveCSS("outline-style", "solid");
  });

  test("the heading the shell focuses after a navigation draws no focus box; Tab still shows the ring", async ({ page }) => {
    await mockAdmin(page, "pagespeed_admin", F.allReplies());
    await openConsole(page, "pagespeed_admin", "#/statistics");
    await ready(page);
    const outlineOf = (target: Locator) => target.evaluate((el) => getComputedStyle(el).outlineStyle);

    // A navigation made with the keyboard: the case Chromium counts as focus-visible.
    await page.getByRole("link", { name: "Histograms", exact: true }).focus();
    await page.keyboard.press("Enter");
    await expect(page).toHaveURL(/#\/histograms$/);
    const h1 = page.getByRole("heading", { level: 1, name: "Histograms" });
    await expect(h1).toBeFocused();
    expect(await outlineOf(h1)).toBe("none");

    // A navigation made by script (no user input at all).
    await page.evaluate(() => {
      window.location.hash = "#/optimizer?section=cache";
    });
    const section = page.locator("#optimizer-cache-heading");
    await expect(section).toBeFocused();
    expect(await outlineOf(section)).toBe("none");

    // The next Tab moves on and the ring is back for keyboard focus.
    await page.keyboard.press("Tab");
    await expectVisibleFocus(page.locator(":focus"));
    await expect(section).not.toHaveClass(/programmatic-focus/);
  });

  test("focus is visible on a search input and a sortable header button", async ({ page }) => {
    await mockAdmin(page, "pagespeed_admin", F.allReplies());
    await openConsole(page, "pagespeed_admin", "#/statistics");
    await ready(page);
    const search = page.getByPlaceholder("Search counters");
    await tabTo(page, search);
    await expectVisibleFocus(search);
    // Statistics renders one table per family, so the "Name" sort button
    // exists per table; any one of them proves the focus point.
    const nameHeader = page.getByRole("button", { name: "Name" }).first();
    await tabTo(page, nameHeader);
    await expectVisibleFocus(nameHeader);
  });

  test("focus is visible on a tab", async ({ page }) => {
    await mockAdmin(page, "pagespeed_admin", { ...F.allReplies(), cache: F.CACHE_STRUCTURE_PURGE_ON });
    await openConsole(page, "pagespeed_admin", "#/caches");
    await ready(page);
    const structureTab = page.getByRole("tab", { name: "Summary" });
    await tabTo(page, structureTab);
    await expectVisibleFocus(structureTab);
  });

  test("focus is visible on the connection banner's Try again button", async ({ page }) => {
    await mockAdmin(page, "pagespeed_admin", { ...F.allReplies(), config: NETWORK_ERROR, stats_json: NETWORK_ERROR });
    await openConsole(page, "pagespeed_admin", "#/statistics");
    const retry = page.getByTestId("connection-banner").getByRole("button", { name: "Try again" });
    await expect(retry).toBeVisible();
    await tabTo(page, retry);
    await expectVisibleFocus(retry);
  });

  test("skip to content moves focus to the page heading", async ({ page }) => {
    await mockAdmin(page, "pagespeed_admin", F.allReplies());
    await openConsole(page, "pagespeed_admin", "#/statistics");
    await ready(page);
    await page.keyboard.press("Tab");
    await expect(page.getByRole("button", { name: "Skip to content" })).toBeFocused();
    await page.keyboard.press("Enter");
    await expect(page.getByRole("heading", { level: 1, name: "Statistics" })).toBeFocused();
  });

  test("the menu button says whether the menu is open", async ({ page }) => {
    await page.setViewportSize({ width: 390, height: 844 });
    await mockAdmin(page, "pagespeed_admin", F.allReplies());
    await openConsole(page, "pagespeed_admin", "#/statistics");
    const toggle = page.getByRole("button", { name: "Toggle menu" });
    await expect(toggle).toHaveAttribute("aria-expanded", "false");
    await toggle.click();
    await expect(toggle).toHaveAttribute("aria-expanded", "true");
  });

  test("a first-load error is announced", async ({ page }) => {
    await mockAdmin(page, "pagespeed_admin", { ...F.allReplies(), stats_json: F.MODULE_FAILURE });
    await openConsole(page, "pagespeed_admin", "#/statistics");
    await expect(page.getByRole("alert")).toContainText("Could not load the statistics.");
  });

  test("a failed first read of the configuration is retried once the connection recovers", async ({ page }) => {
    await mockAdmin(page, "pagespeed_admin", {
      ...F.allReplies(),
      config: (call) => (call === 0 ? NETWORK_ERROR : F.CONFIG_VHOST),
    });
    await openConsole(page, "pagespeed_admin", "#/statistics");
    await ready(page);
    // The first read of /config failed, so the scope still guesses from the
    // path; a later request succeeding (the refresh button) restores the
    // connection and the shell tries /config again.
    await page.getByRole("button", { name: "Refresh", exact: true }).click();
    await expect(page.getByTestId("statistics-scope")).toContainText("www.example.test:80");
  });

  for (const hash of ROUTES) {
    test(`${hash} has one h1 and no skipped heading levels`, async ({ page }) => {
      await mockAdmin(page, "pagespeed_admin", F.allReplies());
      await openConsole(page, "pagespeed_admin", hash);
      await ready(page);
      const levels = await page
        .locator("main")
        .evaluate((m) => [...m.querySelectorAll("h1, h2, h3, h4, h5, h6")].map((h) => Number(h.tagName[1])));
      expect(levels[0]).toBe(1);
      expect(levels.filter((l) => l === 1)).toHaveLength(1);
      for (let i = 1; i < levels.length; i++) expect(levels[i], `${hash}: ${levels.join(",")}`).toBeLessThanOrEqual(levels[i - 1] + 1);
    });
  }
});

test.describe("top bar", () => {
  for (const scheme of ["light", "dark"] as const) {
    test.describe(scheme, () => {
      test.use({ colorScheme: scheme });
      test("is a dark band with white text", async ({ page }) => {
        // The whole-server console: it also carries the host filter.
        await mockAdmin(page, "pagespeed_global_admin", { ...F.allReplies(), config: F.CONFIG_GLOBAL });
        await openConsole(page, "pagespeed_global_admin", "#/overview");
        const topbar = page.locator(".topbar");
        await expect(topbar).toBeVisible();
        await expect(topbar).toHaveCSS(
          "background-color",
          scheme === "dark" ? "rgb(23, 38, 63)" : "rgb(29, 78, 216)",
        );
        await expect(page.getByTestId("console-scope")).toHaveCSS("color", "rgb(255, 255, 255)");
        // The connection dot: the band's own green, not the page's (too dark on the band).
        await expect(page.getByTestId("connection-pill").locator(".status-dot")).toHaveCSS("background-color", "rgb(134, 239, 172)");
        // The logo accent keeps its light fill in dark too: a fill tuned for
        // a light band disappears on the dark one.
        await expect(page.locator(".logo-accent").first()).toHaveCSS("fill", "rgb(96, 165, 250)");
      });
    });
  }
});

test.describe("shortcut dialog", () => {
  for (const viewport of [
    { width: 1440, height: 900 },
    { width: 390, height: 844 },
  ]) {
    test(`is centred at ${viewport.width}x${viewport.height}`, async ({ page }) => {
      await page.setViewportSize(viewport);
      await mockAdmin(page, "pagespeed_admin", F.allReplies());
      await openConsole(page, "pagespeed_admin", "#/overview");
      await page.getByRole("button", { name: "Keyboard shortcuts" }).click();
      const dialog = page.getByRole("dialog");
      await expect(dialog).toBeVisible();
      const box = await dialog.boundingBox();
      expect(box).not.toBeNull();
      expect(Math.abs(box!.x + box!.width / 2 - viewport.width / 2)).toBeLessThanOrEqual(2);
      expect(Math.abs(box!.y + box!.height / 2 - viewport.height / 2)).toBeLessThanOrEqual(2);
      // The trap still works: Tab from the close control wraps inside the dialog.
      await page.keyboard.press("Tab");
      expect(await page.evaluate(() => document.activeElement?.closest("dialog") !== null)).toBe(true);
    });
  }
});

test("the page heading takes focus without a ring for mouse users", async ({ page }) => {
  await mockAdmin(page, "pagespeed_admin", F.allReplies());
  await openConsole(page, "pagespeed_admin", "#/overview");
  await page.locator(".nav-item", { hasText: "Statistics" }).click();
  const h1 = page.getByRole("heading", { level: 1, name: "Statistics" });
  await expect(h1).toBeFocused();
  await expect(h1).toHaveCSS("outline-style", "none");
  // A keyboard-made navigation (g o) moves focus the same way and draws no
  // ring either: that focus is the console's, not the user's. Keyboard Tab
  // focus keeps its ring (the "draws no focus box" case above). (The old
  // page's heading is gone from the DOM by now; the new heading holding
  // focus is what proves focus moved.)
  await page.keyboard.press("g");
  await page.keyboard.press("o");
  const home = page.getByRole("heading", { level: 1, name: "Overview" });
  await expect(home).toBeFocused();
  await expect(home).toHaveCSS("outline-style", "none");
});

test("on a phone the header logo, disclosure toggles and links in tables are 24 px targets", async ({ page }) => {
  await page.setViewportSize({ width: 390, height: 844 });
  await mockAdmin(page, "pagespeed_global_admin", { ...F.allReplies(), config: F.CONFIG_GLOBAL });
  await openConsole(page, "pagespeed_global_admin", "#/statistics");
  await expect(page.locator("details.stat-group summary").first()).toBeVisible();
  const heights = await page.evaluate(() => {
    const h = (el: Element | null) => (el === null ? null : el.getBoundingClientRect().height);
    const links = [...document.querySelectorAll("td a, th a")].map((a) => Math.min(...[...a.getClientRects()].map((r) => r.height)));
    return {
      logo: h(document.querySelector(".topbar-logo-link")),
      summaries: [...document.querySelectorAll("summary")].map((s) => s.getBoundingClientRect().height).filter((x) => x > 0),
      links,
    };
  });
  expect(heights.logo).toBeGreaterThanOrEqual(24);
  expect(heights.summaries.length).toBeGreaterThan(0);
  expect(Math.min(...heights.summaries)).toBeGreaterThanOrEqual(24);
  for (const l of heights.links) expect(l).toBeGreaterThanOrEqual(24);
});

// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.

// The phone shell and card tables, at a common phone size: 390x844, and the
// drawer as a keyboard user meets it at 390, 320 and 640 px.
// Self-contained (support/mock-admin.ts); run after build.sh.

import { expect, test, type Page } from "@playwright/test";
import * as F from "./support/fixtures";
import { mockAdmin, openConsole } from "./support/mock-admin";

test.use({ locale: "en-US", timezoneId: "UTC" });

const PHONE = { width: 390, height: 844 } as const;
// The HTML cache page's height on a phone, serving, with everything at its
// default. Measured with the latency card, whole figures and the bar form of
// "How an HTML page is answered" with its timing table; only lowered.
// Measured on the Linux fonts CI runs with (6,385 px), plus about 3%: the
// same page is shorter with other systems' fonts.
const HTML_CACHE_PHONE_HEIGHT = 6_580;

test.describe("the phone shell", () => {
  test("the drawer names which console it is", async ({ page }) => {
    await page.setViewportSize(PHONE);
    await mockAdmin(page, "pagespeed_admin", F.allReplies());
    await openConsole(page, "pagespeed_admin", "#/overview");
    await page.getByRole("button", { name: "Toggle menu" }).click();
    await expect(page.locator(".drawer-chip")).toHaveText("www.example.test:80 — open the whole-server console");
  });

  test("the whole-server drawer says so", async ({ page }) => {
    await page.setViewportSize(PHONE);
    await mockAdmin(page, "pagespeed_global_admin", { ...F.allReplies(), config: F.CONFIG_GLOBAL });
    await openConsole(page, "pagespeed_global_admin", "#/overview");
    await page.getByRole("button", { name: "Toggle menu" }).click();
    await expect(page.locator(".drawer-chip")).toHaveText("Whole server");
  });

  test("the drawer closes on a keyboard navigation, not just a tap", async ({ page }) => {
    await page.setViewportSize(PHONE);
    await mockAdmin(page, "pagespeed_admin", F.allReplies());
    await openConsole(page, "pagespeed_admin", "#/overview");
    const toggle = page.getByRole("button", { name: "Toggle menu" });
    await toggle.click();
    await expect(toggle).toHaveAttribute("aria-expanded", "true");
    await page.keyboard.press("g");
    await page.keyboard.press("s"); // Statistics
    await expect(page.getByRole("heading", { level: 1, name: "Statistics" })).toBeVisible();
    await expect(toggle).toHaveAttribute("aria-expanded", "false");
  });

  test("the document scrolls and the top bar stays put", async ({ page }) => {
    await page.setViewportSize(PHONE);
    await mockAdmin(page, "pagespeed_admin", F.allReplies());
    await openConsole(page, "pagespeed_admin", "#/statistics");
    await expect(page.getByRole("heading", { level: 1, name: "Statistics" })).toBeVisible();
    const scrolled = await page.evaluate(() => {
      document.scrollingElement!.scrollTop = 600;
      return document.scrollingElement!.scrollTop;
    });
    expect(scrolled).toBeGreaterThan(0);
    const top = await page.evaluate(() => document.querySelector(".topbar")!.getBoundingClientRect().top);
    expect(top).toBe(0);
    expect(
      await page.evaluate(
        () => document.scrollingElement!.scrollWidth <= document.scrollingElement!.clientWidth + 1,
      ),
    ).toBe(true);
  });
});

test("the Purge view fits a phone: its hints wrap instead of scrolling sideways", async ({ page }) => {
  await page.setViewportSize(PHONE);
  await mockAdmin(page, "pagespeed_global_admin", { ...F.allReplies(), config: F.CONFIG_GLOBAL, cache: F.CACHE_STRUCTURE_PURGE_ON });
  await openConsole(page, "pagespeed_global_admin", "#/caches?view=purge");
  const hint = page.getByTestId("purge-url-hint");
  await expect(hint).toBeVisible();
  await expect(page.getByTestId("purge-all-hint")).toBeVisible();
  // Both hints are longer than one phone line, so they are on more than one.
  const lineHeight = await hint.evaluate((el) => {
    const style = getComputedStyle(el);
    return Number.parseFloat(style.lineHeight) || Number.parseFloat(style.fontSize) * 1.2;
  });
  expect(await hint.evaluate((el) => el.getBoundingClientRect().height)).toBeGreaterThan(lineHeight * 1.5);
  expect(
    await page.evaluate(
      () => document.scrollingElement!.scrollWidth <= document.scrollingElement!.clientWidth + 1,
    ),
  ).toBe(true);
});

test("the HTML cache page on a phone: the hit rate before the latency lead, in a bounded page", async ({ page }) => {
  await page.setViewportSize(PHONE);
  const serving = "Version: 15: on\n\nOptions\n  DaemonHtmlCache (dhc)   serve-cached-html\n";
  const base = F.STATS_VHOST.body as { variables: Record<string, number> };
  await mockAdmin(page, "pagespeed_admin", {
    ...F.allReplies(),
    config: F.ok({ config: serving, effective_config: serving }),
    stats_json: F.ok({
      ...base,
      variables: {
        ...base.variables,
        daemon_html_latency_since_ms: 1_789_990_000_000,
        daemon_html_evaluated: 4_000,
        daemon_html_refused: 2_000,
        daemon_html_stored: 1_500,
        daemon_html_served_html: 2_460,
        daemon_html_refused_cookie_request: 900,
        daemon_html_refused_private: 300,
        daemon_html_refused_no_lifetime: 200,
        daemon_html_refused_no_lifetime_absent: 120,
        daemon_html_refused_no_lifetime_no_cache: 80,
        daemon_html_fallthrough_absent: 1_200,
        daemon_html_fallthrough_stale: 500,
        daemon_html_fallthrough_method: 18,
      },
    }),
    histograms: F.htmlLatencyHistograms(),
  });
  await openConsole(page, "pagespeed_admin", "#/html-cache");
  await expect(page.getByTestId("latency-lead")).toBeVisible();
  const top = async (testid: string) => page.getByTestId(testid).evaluate((el) => el.getBoundingClientRect().top + window.scrollY);
  // The hit rate comes first, the latency card's lead after the outcomes.
  expect(await top("html-cache-hit-rate")).toBeLessThan(await top("latency-lead"));
  // Everything at its default: the strips, the table and "All counters" closed.
  expect(await page.evaluate(() => document.documentElement.scrollHeight)).toBeLessThanOrEqual(HTML_CACHE_PHONE_HEIGHT);
});

// The drawer layout applies to a phone and to a desktop window at 200% zoom
// and more (640 px is a 1280 px window at 200%).
for (const width of [390, 320, 640]) {
  test.describe(`the drawer at ${width} px`, () => {
    const nav = (page: Page) => page.locator("#console-nav");
    const main = (page: Page) => page.locator("main");
    const toggleOf = (page: Page) => page.getByRole("button", { name: "Toggle menu" });
    /** Where the focus is: "nav", "main", "topbar" or "none". */
    const focusPlace = (page: Page) =>
      page.evaluate(() => {
        const el = document.activeElement;
        if (el === null || el === document.body) return "none";
        if (el.closest("#console-nav")) return "nav";
        if (el.closest("main")) return "main";
        return el.closest(".topbar") ? "topbar" : "none";
      });
    async function tabStops(page: Page, presses: number): Promise<string[]> {
      const places: string[] = [];
      for (let i = 0; i < presses; i++) {
        await page.keyboard.press("Tab");
        places.push(await focusPlace(page));
      }
      return places;
    }

    /** Whether Chromium's own accessibility tree leaves the element out because it is inert. */
    async function inertInAccessibilityTree(page: Page, selector: string): Promise<boolean> {
      const cdp = await page.context().newCDPSession(page);
      try {
        const { root } = await cdp.send("DOM.getDocument");
        const { nodeId } = await cdp.send("DOM.querySelector", { nodeId: root.nodeId, selector });
        const { nodes } = await cdp.send("Accessibility.getPartialAXTree", { nodeId, fetchRelatives: false });
        const node = nodes[0];
        return node.ignored === true && (node.ignoredReasons ?? []).some((reason) => reason.name === "inertElement");
      } finally {
        await cdp.detach();
      }
    }
    async function shiftTabStops(page: Page, presses: number): Promise<string[]> {
      const places: string[] = [];
      for (let i = 0; i < presses; i++) {
        await page.keyboard.press("Shift+Tab");
        places.push(await focusPlace(page));
      }
      return places;
    }

    async function open(page: Page, hash = "#/statistics") {
      await page.setViewportSize({ width, height: 844 });
      await mockAdmin(page, "pagespeed_admin", F.allReplies());
      await openConsole(page, "pagespeed_admin", hash);
      await expect(page.getByRole("heading", { level: 1 })).toBeVisible();
      await expect(page.locator("main .loading")).toHaveCount(0);
    }

    test("closed, the drawer is out of the tab order", async ({ page }) => {
      await open(page);
      await expect(nav(page)).toHaveAttribute("inert", "");
      await expect(main(page)).not.toHaveAttribute("inert");
      await toggleOf(page).focus();
      const places = await tabStops(page, 12);
      expect(places).not.toContain("nav");
      expect(places).toContain("main");
    });

    test("it opens with the focus on the current page's link, and Tab stays out of the page behind it", async ({ page }) => {
      await open(page);
      await toggleOf(page).focus();
      await page.keyboard.press("Enter");
      await expect(toggleOf(page)).toHaveAttribute("aria-expanded", "true");
      await expect(nav(page)).not.toHaveAttribute("inert");
      await expect(main(page)).toHaveAttribute("inert", "");
      const current = nav(page).getByRole("link", { name: "Statistics", exact: true });
      await expect(current).toHaveAttribute("aria-current", "page");
      await expect(current).toBeFocused();
      // More presses than the drawer and the top bar have stops: the focus goes round, never behind.
      const places = await tabStops(page, 40);
      expect(places).not.toContain("main");
      expect(places).toContain("nav");
      expect(places).toContain("topbar");
      // The page did not scroll sideways or away under the drawer.
      expect(await page.evaluate(() => document.scrollingElement!.scrollLeft)).toBe(0);
    });

    test("the accessibility tree leaves out the closed drawer, and the page behind an open one", async ({ page }) => {
      await open(page);
      expect(await inertInAccessibilityTree(page, "#console-nav")).toBe(true);
      expect(await inertInAccessibilityTree(page, "main")).toBe(false);
      await toggleOf(page).click();
      await expect(toggleOf(page)).toHaveAttribute("aria-expanded", "true");
      expect(await inertInAccessibilityTree(page, "#console-nav")).toBe(false);
      expect(await inertInAccessibilityTree(page, "main")).toBe(true);
    });

    test("Shift+Tab keeps the same bounds: never into the closed drawer, never behind the open one", async ({ page }) => {
      await open(page);
      await page.getByRole("heading", { level: 1, name: "Statistics" }).evaluate((el: HTMLElement) => {
        el.setAttribute("tabindex", "-1");
        el.focus();
      });
      const closed = await shiftTabStops(page, 8);
      expect(closed).not.toContain("nav");
      expect(closed).toContain("topbar");
      await toggleOf(page).focus();
      await page.keyboard.press("Enter");
      await expect(nav(page).getByRole("link", { name: "Statistics", exact: true })).toBeFocused();
      const opened = await shiftTabStops(page, 40);
      expect(opened).not.toContain("main");
      expect(opened).toContain("nav");
      expect(opened).toContain("topbar");
    });

    test("with the shortcuts dialog over the open drawer, Escape closes the dialog first, then the drawer", async ({ page }) => {
      await open(page);
      await toggleOf(page).click();
      const current = nav(page).getByRole("link", { name: "Statistics", exact: true });
      await expect(current).toBeFocused();
      await page.keyboard.press("?");
      const dialog = page.getByRole("dialog");
      await expect(dialog).toBeVisible();
      await page.keyboard.press("Escape");
      await expect(dialog).toBeHidden();
      await expect(toggleOf(page)).toHaveAttribute("aria-expanded", "true");
      await expect(current).toBeFocused();
      // The shell hears of the dialog's closing through its close event, a
      // moment after the dialog is gone: press again until the drawer has heard.
      await expect(async () => {
        await page.keyboard.press("Escape");
        await expect(toggleOf(page)).toHaveAttribute("aria-expanded", "false", { timeout: 500 });
      }).toPass({ timeout: 5000 });
      await expect(toggleOf(page)).toBeFocused();
    });

    test("the search shortcut closes an open drawer and reaches the page's search box", async ({ page }) => {
      await open(page);
      await toggleOf(page).click();
      await expect(nav(page).getByRole("link", { name: "Statistics", exact: true })).toBeFocused();
      await page.keyboard.press("/");
      await expect(toggleOf(page)).toHaveAttribute("aria-expanded", "false");
      await expect(page.locator("main input[type='text'], main input[type='search']").first()).toBeFocused();
      await expect(main(page)).not.toHaveAttribute("inert");
    });

    test("on a page without a search box the search shortcut leaves the open drawer alone", async ({ page }) => {
      await open(page, "#/about");
      await toggleOf(page).click();
      const current = nav(page).locator("a[aria-current='page']");
      await expect(current).toBeFocused();
      await page.keyboard.press("/");
      await expect(toggleOf(page)).toHaveAttribute("aria-expanded", "true");
      await expect(current).toBeFocused();
    });

    test("Escape closes it and returns the focus to the menu button", async ({ page }) => {
      await open(page);
      await toggleOf(page).click();
      await expect(nav(page).getByRole("link", { name: "Statistics", exact: true })).toBeFocused();
      await page.keyboard.press("Tab");
      await page.keyboard.press("Escape");
      await expect(toggleOf(page)).toHaveAttribute("aria-expanded", "false");
      await expect(toggleOf(page)).toBeFocused();
      await expect(nav(page)).toHaveAttribute("inert", "");
      await expect(main(page)).not.toHaveAttribute("inert");
      // Escape with the drawer closed is nobody's key.
      await page.keyboard.press("Escape");
      await expect(toggleOf(page)).toBeFocused();
      await expect(toggleOf(page)).toHaveAttribute("aria-expanded", "false");
    });

    test("the backdrop and the current page's own link close it without losing the focus", async ({ page }) => {
      await open(page);
      await toggleOf(page).click();
      await expect(nav(page).getByRole("link", { name: "Statistics", exact: true })).toBeFocused();
      await page.locator(".backdrop").click({ position: { x: width - 10, y: 400 } });
      await expect(toggleOf(page)).toHaveAttribute("aria-expanded", "false");
      await expect(toggleOf(page)).toBeFocused();
      await toggleOf(page).click();
      await page.keyboard.press("Enter"); // the current page's link: no navigation follows
      await expect(toggleOf(page)).toHaveAttribute("aria-expanded", "false");
      await expect(toggleOf(page)).toBeFocused();
      await expect(page.getByRole("heading", { level: 1, name: "Statistics" })).toBeVisible();
    });

    test("another page's link closes it and the focus lands on the new page's heading", async ({ page }) => {
      await open(page);
      await toggleOf(page).click();
      await nav(page).getByRole("link", { name: "Histograms", exact: true }).click();
      await expect(page.getByRole("heading", { level: 1, name: "Histograms" })).toBeFocused();
      await expect(toggleOf(page)).toHaveAttribute("aria-expanded", "false");
      await expect(nav(page)).toHaveAttribute("inert", "");
      await expect(main(page)).not.toHaveAttribute("inert");
    });

    test("the skip link closes an open drawer and reaches the page heading", async ({ page }) => {
      await open(page);
      await toggleOf(page).click();
      const skip = page.getByRole("button", { name: "Skip to content" });
      await skip.focus();
      await page.keyboard.press("Enter");
      await expect(page.getByRole("heading", { level: 1, name: "Statistics" })).toBeFocused();
      await expect(toggleOf(page)).toHaveAttribute("aria-expanded", "false");
    });

    test("the drawer slides only when motion is welcome", async ({ page }) => {
      await page.emulateMedia({ reducedMotion: "no-preference" });
      await open(page);
      const duration = () => nav(page).evaluate((el) => getComputedStyle(el).transitionDuration);
      expect(await duration()).toBe("0.2s");
      await page.emulateMedia({ reducedMotion: "reduce" });
      expect(await duration()).toBe("0s");
      // Without the slide it is in place at once.
      await toggleOf(page).click();
      expect(await nav(page).evaluate((el) => el.getBoundingClientRect().left)).toBe(0);
    });
  });
}

test.describe("the sidebar on a desktop", () => {
  test("is never inert, and growing the window out of the drawer layout closes the drawer", async ({ page }) => {
    await page.setViewportSize({ width: 1280, height: 800 });
    await mockAdmin(page, "pagespeed_admin", F.allReplies());
    await openConsole(page, "pagespeed_admin", "#/statistics");
    await expect(page.getByRole("heading", { level: 1, name: "Statistics" })).toBeVisible();
    const nav = page.locator("#console-nav");
    const main = page.locator("main");
    await expect(nav).not.toHaveAttribute("inert");
    await expect(main).not.toHaveAttribute("inert");
    await expect(nav.getByRole("link", { name: "Statistics", exact: true })).toBeVisible();

    await page.setViewportSize(PHONE);
    await expect(nav).toHaveAttribute("inert", "");
    const toggle = page.getByRole("button", { name: "Toggle menu" });
    await toggle.click();
    await expect(main).toHaveAttribute("inert", "");
    await page.setViewportSize({ width: 1280, height: 800 });
    await expect(nav).not.toHaveAttribute("inert");
    await expect(main).not.toHaveAttribute("inert");
    await page.setViewportSize(PHONE);
    await expect(toggle).toHaveAttribute("aria-expanded", "false");
    await expect(nav).toHaveAttribute("inert", "");
  });

  test("shrinking the window into the drawer layout with the focus in the sidebar moves it to the menu button", async ({ page }) => {
    await page.setViewportSize({ width: 1280, height: 800 });
    await mockAdmin(page, "pagespeed_admin", F.allReplies());
    await openConsole(page, "pagespeed_admin", "#/statistics");
    await expect(page.getByRole("heading", { level: 1, name: "Statistics" })).toBeVisible();
    const link = page.locator("#console-nav").getByRole("link", { name: "Histograms", exact: true });
    await link.focus();
    await expect(link).toBeFocused();
    await page.setViewportSize(PHONE);
    const toggle = page.getByRole("button", { name: "Toggle menu" });
    await expect(toggle).toBeFocused();
    await expect(toggle).toHaveAttribute("aria-expanded", "false");
    // A focus in the page is left where it is.
    await page.setViewportSize({ width: 1280, height: 800 });
    const search = page.locator("main input[type='text'], main input[type='search']").first();
    await search.focus();
    await page.setViewportSize(PHONE);
    await expect(search).toBeFocused();
  });
});

test.describe("card tables", () => {
  test("the URL index stacks into labelled cards with every value visible", async ({ page }) => {
    await page.setViewportSize(PHONE);
    await mockAdmin(page, "pagespeed_global_admin", {
      ...F.allReplies(),
      config: F.CONFIG_GLOBAL,
      "v1/daemon/cache/urls": F.URLS_TWO_PAGES,
    });
    await openConsole(page, "pagespeed_global_admin", "#/urls");
    const table = page.getByTestId("urls-table");
    await expect(table.locator("thead").first()).toHaveCSS("position", "absolute");
    const hero = table.locator("tbody tr", { hasText: "hero.png" });
    await expect(hero).toBeVisible();
    await expect(hero.locator("[data-label='Host']")).toHaveText("www.example.test");
    await expect(hero.locator("[data-label='Stored entries']")).toHaveText("2");
    // No row on this page is on hold: the column is left out.
    await expect(hero.locator("[data-label='On hold']")).toHaveCount(0);
    expect(
      await page.evaluate(
        () => document.scrollingElement!.scrollWidth <= document.scrollingElement!.clientWidth + 1,
      ),
    ).toBe(true);
    // Every card sits on one surface colour: the table's zebra striping and
    // hover tint belong to the desktop table, not to the stacked cards.
    const cards = table.locator("tbody tr");
    const surfaces = await cards.evaluateAll((rows) =>
      rows.map((row) => getComputedStyle(row).backgroundColor),
    );
    expect(surfaces.length).toBeGreaterThan(1);
    expect(new Set(surfaces).size).toBe(1);
    await cards.nth(1).hover();
    expect(await cards.nth(1).evaluate((el) => getComputedStyle(el).backgroundColor)).toBe(surfaces[0]);
  });

  test("the URL detail variants stack the same way", async ({ page }) => {
    await page.setViewportSize(PHONE);
    await mockAdmin(page, "pagespeed_global_admin", {
      ...F.allReplies(),
      config: F.CONFIG_GLOBAL,
      "v1/daemon/cache/alternates": F.ALTERNATES_HERO,
    });
    await openConsole(
      page, "pagespeed_global_admin",
      "#/urls/detail?url=%2Fhero.png&host=www.example.test&scheme=https",
    );
    const table = page.getByTestId("variants-table");
    await expect(table.locator("thead").first()).toHaveCSS("position", "absolute");
    const webp = table.locator("tbody tr", { hasText: "webp" });
    await expect(webp.locator("[data-label='Size']")).toContainText("KB");
    await expect(webp.locator("[data-label='Responses']")).toHaveText("1,042");
  });
});

test.describe("the narrowest phones", () => {
  test("at 320 px the gutter is a step smaller, cards give the text room, and nothing scrolls sideways", async ({ page }) => {
    await page.setViewportSize({ width: 320, height: 800 });
    await mockAdmin(page, "pagespeed_global_admin", { ...F.allReplies(), config: F.CONFIG_GLOBAL });
    await openConsole(page, "pagespeed_global_admin", "#/overview");
    await expect(page.getByRole("heading", { level: 1 })).toBeVisible();
    await expect(page.locator("main .loading")).toHaveCount(0);
    expect(await page.locator(".content").evaluate((el) => getComputedStyle(el).paddingLeft)).toBe("16px");
    const card = page.locator("main .card").first();
    await expect(card).toBeVisible();
    const pad = await card.evaluate((el) => {
      const s = getComputedStyle(el);
      return [s.paddingTop, s.paddingRight, s.paddingBottom, s.paddingLeft];
    });
    expect(pad).toEqual(["8px", "16px", "8px", "16px"]);
    expect(
      await page.evaluate(() => document.scrollingElement!.scrollWidth <= document.scrollingElement!.clientWidth + 1),
    ).toBe(true);
  });
});

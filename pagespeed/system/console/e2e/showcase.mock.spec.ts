// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.

// The visitor view a public console opens on. Self-contained
// (support/mock-admin.ts); run after build.sh.

import { expect, test } from "@playwright/test";
import * as F from "./support/fixtures";
import { mockAdmin, openConsole, type Responder } from "./support/mock-admin";

test.use({ locale: "en-US", timezoneId: "UTC" });

const PUBLIC = "Version: 18: on\n\nOptions\n  PublicAdminAccess (paa)                True\n";
const publicReplies = () => ({
  ...F.allReplies(),
  config: { status: 200, body: { config: PUBLIC, effective_config: PUBLIC, scope: "global", host: "" } },
  stats_json: F.statsDelivered(26 * 3_600_000),
  "v1/daemon/cache/urls": F.ok({
    urls: [
      { url: "/style.css", hostname: "www.example.test", scheme: "https", alternate_count: 9, cache_key: "https://www.example.test/style.css" },
      { url: "/hero.png", hostname: "www.example.test", scheme: "https", alternate_count: 4, cache_key: "https://www.example.test/hero.png" },
    ],
    offset: 0, limit: 500, next_offset: 2, has_more: false, total: 2,
  }),
  "v1/daemon/cache/alternates": F.ALTERNATES_HERO,
  "v1/daemon/cache/content": F.CONTENT_HERO,
});

test("a public console opens on the visitor view: the sentence, three figures, one image before and after, and the way to the full console", async ({ page }) => {
  await page.clock.install();
  const mock = await mockAdmin(page, "pagespeed_global_admin", publicReplies());
  await openConsole(page, "pagespeed_global_admin");
  await expect(page).toHaveURL(/#\/showcase$/);
  // The heading names the product, not the console's word for the page; the menu marks no page
  // as current (this is not the Overview); a link leads to the product's site.
  await expect(page.getByRole("heading", { level: 1, name: "mod_pagespeed on this server" })).toBeVisible();
  await expect(page.locator("nav a[aria-current='page']")).toHaveCount(0);
  await expect(page.getByTestId("showcase-product")).toHaveAttribute("href", "https://modpagespeed.com");
  await expect(page.getByTestId("showcase-sentence")).toHaveText(
    "mod_pagespeed optimizes web pages and their images, scripts and styles on the fly, in the web server.",
  );
  await expect(page.getByTestId("showcase-figures").locator("section")).toHaveCount(3);
  await expect(page.getByTestId("showcase-figure-module")).toContainText("Saved by the module");
  await expect(page.getByTestId("showcase-figure-module")).toContainText("sizes before compression, since the web server started");
  await expect(page.getByTestId("showcase-figure-served")).toContainText("Served optimized");
  await expect(page.getByTestId("showcase-figure-optimizer")).toContainText("From the optimizer's cache");
  await expect(page.getByTestId("showcase-figure-optimizer")).toContainText("Not included in Saved by the module.");
  // No control writes: no form, and the one button only reads. Nothing reads the
  // URL index or a URL's copies before the visitor asks, not on a refresh either.
  await expect(page.locator("main form")).toHaveCount(0);
  await expect(page.locator("main button")).toHaveCount(1);
  const ask = page.getByTestId("showcase-pair-show");
  await expect(ask).toHaveText("Show a before-and-after example");
  const stats = mock.calls("stats_json");
  await page.clock.runFor(16_000);
  await expect.poll(() => mock.calls("stats_json")).toBeGreaterThan(stats);
  expect(mock.calls("v1/daemon/cache/urls")).toBe(0);
  expect(mock.calls("v1/daemon/cache/alternates")).toBe(0);
  await expect(page.getByTestId("showcase-pair")).toHaveCount(0);
  // On the click: one read of the index and one of the URL's copies.
  await ask.click();
  // The image with the most stored copies (style.css is not an image), and of its copies with an
  // original of the same shape to show beside it, a WebP one: the AVIF copy saved more, but a WebP
  // or JPEG copy is shown first, so the note does not say the copy shown saved the most.
  await expect(page.getByTestId("showcase-pair-url")).toHaveText("https://www.example.test/hero.png");
  // Only part of the index is read: the image is not claimed to be the one with the most copies.
  await expect(page.getByTestId("showcase-pair-note")).toHaveText(
    "https://www.example.test/hero.png: an image in the cache of 30 KB or more, beside one of its optimized copies (a WebP or JPEG copy where there is one).",
  );
  await expect(page.getByTestId("showcase-pair-before")).toHaveText("Before: the original, 44.2 KB");
  await expect(page.getByTestId("showcase-pair-after")).toHaveText("After: WebP, 30.3 KB, 31% smaller");
  await expect(page.getByTestId("showcase-pair").locator("img")).toHaveCount(2, { timeout: 10_000 });
  await expect(page.getByTestId("showcase-pair-show")).toHaveCount(0);
  expect(mock.calls("v1/daemon/cache/urls")).toBe(1);
  expect(mock.calls("v1/daemon/cache/alternates")).toBe(1);
  // A reload within the hour shows the same example without reading the cache again.
  await page.reload();
  await expect(page.getByTestId("showcase-pair-url")).toHaveText("https://www.example.test/hero.png");
  expect(mock.calls("v1/daemon/cache/urls")).toBe(1);
  expect(mock.calls("v1/daemon/cache/alternates")).toBe(1);
  // The full console is one link away.
  await page.getByTestId("showcase-operator").click();
  await expect(page).toHaveURL(/#\/overview$/);
  await expect(page.getByTestId("health-strip")).toBeVisible();
});

test("the example: a cache with no image to show says so once, and the answer is kept for the hour", async ({ page }) => {
  const mock = await mockAdmin(page, "pagespeed_global_admin", { ...publicReplies(), "v1/daemon/cache/urls": F.ok({ urls: [], offset: 0, limit: 500, next_offset: 0, has_more: false, total: 0 }) });
  await openConsole(page, "pagespeed_global_admin");
  await page.getByTestId("showcase-pair-show").click();
  await expect(page.getByTestId("showcase-pair-none")).toHaveText("The cache holds no image with a smaller copy to show.");
  await page.reload();
  await expect(page.getByTestId("showcase-pair-none")).toBeVisible();
  expect(mock.calls("v1/daemon/cache/urls")).toBe(1);
  expect(mock.calls("v1/daemon/cache/alternates")).toBe(0);
});

// One fixture, two pages: the visitor view states what Overview's tiles state.
for (const [name, stats] of [
  ["a steady server", F.statsDelivered(26 * 3_600_000)],
  ["a server that just started", F.statsDelivered(20_000)],
  // The optimizer's cache saved under 1%: Overview keeps that figure off its tiles; the visitor view keeps the tile.
  ["a minor figure from the optimizer's cache", F.statsDelivered(26 * 3_600_000, { ipro_daemon_served_image_optimized_bytes: 6_280_000, ipro_daemon_served_css_optimized_bytes: 412_000 })],
  // The module's copies came out larger than the originals.
  ["a larger result", F.statsDelivered(26 * 3_600_000, { image_served_optimized_bytes: 50_000_000, css_served_optimized_bytes: 2_403_311, javascript_served_optimized_bytes: 9_120_448 })],
  // No in-place request counted: Overview shows no served share; the visitor view's tile says none was counted.
  ["no in-place requests", F.statsDelivered(26 * 3_600_000, { ipro_daemon_served: 0, ipro_daemon_served_original: 0, ipro_daemon_fallthrough: 0 })],
] as const) {
  test(`the visitor view's figures are Overview's: ${name}`, async ({ page }) => {
    await mockAdmin(page, "pagespeed_global_admin", { ...publicReplies(), stats_json: stats });
    const value = async (tile: string): Promise<string | null> => {
      const t = page.getByTestId(tile);
      return (await t.count()) === 0 ? null : ((await t.locator(".stat-tile-value").textContent()) ?? "").trim();
    };
    await openConsole(page, "pagespeed_global_admin", "#/overview");
    await expect(page.getByTestId("overview-tiles")).toBeVisible();
    // The module tile's base as Overview words it ("36.7 MB of 54.4 MB", "40 B more than 1,000 B").
    const overviewBase = ((await page.getByTestId("module-bytes-saved").textContent()) ?? "").trim().split(/,? since /)[0];
    const overview = [await value("tile-rewriting"), await value("tile-cache"), await value("tile-served")];
    await page.goto(page.url().replace(/#.*$/, "#/showcase"));
    await expect(page.getByTestId("showcase-figures")).toBeVisible();
    const view = [await value("showcase-figure-module"), await value("showcase-figure-optimizer"), await value("showcase-figure-served")];
    // Where Overview shows a tile, the values agree; the visitor view keeps all three tiles on every read.
    expect(view.map((v, i) => (overview[i] === null ? null : v))).toEqual(overview);
    expect(view.filter((v) => v === null)).toEqual([]);
    const viewBase = ((await page.getByTestId("showcase-figure-module").locator(".stat-tile-context").textContent()) ?? "").split(", sizes before compression")[0];
    expect(viewBase).toBe(overviewBase);
  });
}

test("almost every request served optimized reads 'over 99%' on Overview and on the visitor view, never '100%'", async ({ page }) => {
  const stats = F.statsDelivered(26 * 3_600_000, { ipro_daemon_served: 9_960, ipro_daemon_served_original: 0, ipro_daemon_fallthrough: 40 });
  await mockAdmin(page, "pagespeed_global_admin", { ...publicReplies(), stats_json: stats });
  await openConsole(page, "pagespeed_global_admin", "#/overview");
  await expect(page.getByTestId("tile-served").locator(".stat-tile-value")).toHaveText("over 99%");
  await page.goto(page.url().replace(/#.*$/, "#/showcase"));
  await expect(page.getByTestId("showcase-figure-served").locator(".stat-tile-value")).toHaveText("over 99%");
});

test("a public console opened at a named page opens that page", async ({ page }) => {
  await mockAdmin(page, "pagespeed_global_admin", publicReplies());
  await openConsole(page, "pagespeed_global_admin", "#/savings");
  await expect(page.getByRole("heading", { level: 1, name: "Savings" })).toBeVisible();
  await expect(page).toHaveURL(/#\/savings$/);
});

test("a console that is not public opens on the Overview, as before", async ({ page }) => {
  await mockAdmin(page, "pagespeed_global_admin", { ...F.allReplies(), config: F.CONFIG_GLOBAL });
  await openConsole(page, "pagespeed_global_admin");
  await expect(page.getByTestId("health-strip")).toBeVisible();
  await expect(page.getByTestId("showcase-sentence")).toHaveCount(0);
});

test("a public per-host console opens on its Overview, not the visitor view", async ({ page }) => {
  const text = "Version: 18: on\n\nOptions\n  PublicAdminAccess (paa)                True\n";
  const mock = await mockAdmin(page, "pagespeed_admin", {
    ...F.allReplies(),
    config: { status: 200, body: { config: text, effective_config: text, scope: "vhost", host: "static.example.test:80" } },
    stats_json: F.statsDelivered(8 * 3_600_000),
  });
  await openConsole(page, "pagespeed_admin");
  await expect(page.getByTestId("health-strip")).toBeVisible();
  await expect(page).not.toHaveURL(/#\/showcase$/);
  await expect(page.getByTestId("showcase-sentence")).toHaveCount(0);
  expect(mock.calls("v1/daemon/cache/urls")).toBe(0);
});

test("a per-host console opened at the visitor view states its host's own figures and offers no example", async ({ page }) => {
  const text = "Version: 18: on\n\nOptions\n  PublicAdminAccess (paa)                True\n";
  await mockAdmin(page, "pagespeed_admin", {
    ...F.allReplies(),
    config: { status: 200, body: { config: text, effective_config: text, scope: "vhost", host: "static.example.test:80" } },
    stats_json: F.statsDelivered(8 * 3_600_000),
  });
  await openConsole(page, "pagespeed_admin", "#/showcase");
  await expect(page.getByTestId("showcase-scope")).toContainText("This host (static.example.test:80)");
  await expect(page.getByTestId("showcase-figure-module")).toBeVisible();
  await expect(page.getByTestId("showcase-pair-show")).toHaveCount(0);
});

test("a failed statistics read says so, with Try again", async ({ page }) => {
  await mockAdmin(page, "pagespeed_global_admin", { ...publicReplies(), stats_json: { status: 500, body: "" } });
  await openConsole(page, "pagespeed_global_admin");
  await expect(page).toHaveURL(/#\/showcase$/);
  await expect(page.getByRole("button", { name: "Try again" })).toBeVisible();
  await expect(page.getByTestId("showcase-figures")).toHaveCount(0);
});

test("a failed later read keeps the figures and says how old they are", async ({ page }) => {
  await page.clock.install();
  const ok = F.statsDelivered(26 * 3_600_000);
  await mockAdmin(page, "pagespeed_global_admin", {
    ...publicReplies(),
    stats_json: (call, request) => (call === 0 ? (ok as (c: number, r: typeof request) => ReturnType<typeof F.ok>)(call, request) : { status: 500, body: "" }),
  });
  await openConsole(page, "pagespeed_global_admin");
  await expect(page.getByTestId("showcase-figures")).toBeVisible();
  await page.clock.runFor(16_000);
  await expect(page.getByTestId("refresh-notice")).toContainText("Could not refresh. Showing figures from");
  await expect(page.getByTestId("showcase-figures")).toBeVisible();
});

test("phone: the visitor view fits without sideways scroll", async ({ page }) => {
  await page.setViewportSize({ width: 375, height: 800 });
  await mockAdmin(page, "pagespeed_global_admin", publicReplies());
  await openConsole(page, "pagespeed_global_admin");
  await page.getByTestId("showcase-pair-show").click();
  await expect(page.getByTestId("showcase-pair-after")).toBeVisible();
  expect(await page.evaluate(() => document.scrollingElement!.scrollWidth <= document.scrollingElement!.clientWidth + 1)).toBe(true);
});

test("the example passes over a small icon for a large photo, and reads no other URL's copies", async ({ page }) => {
  // The icon has the most copies; the photo comes later in the index. Each URL's copies, scaled from the hero's.
  const hero = F.ALTERNATES_HERO.body as { alternates: Array<Record<string, unknown>> };
  const scaled = (url: string, factor: number) =>
    F.ok({
      ...(F.ALTERNATES_HERO.body as object),
      url,
      cache_key: `https://www.example.test${url}`,
      alternates: hero.alternates.map((a) =>
        a.is_sentinel ? a : { ...a, size: Math.round((a.size as number) * factor), original_size: Math.round((a.original_size as number) * factor) },
      ),
    });
  const asked: string[] = [];
  const mock = await mockAdmin(page, "pagespeed_global_admin", {
    ...publicReplies(),
    "v1/daemon/cache/urls": F.ok({
      urls: [
        { url: "/apple-touch-icon.png", hostname: "www.example.test", scheme: "https", alternate_count: 9, cache_key: "https://www.example.test/apple-touch-icon.png" },
        { url: "/logo.png", hostname: "www.example.test", scheme: "https", alternate_count: 8, cache_key: "https://www.example.test/logo.png" },
        { url: "/gallery/photo.jpg", hostname: "www.example.test", scheme: "https", alternate_count: 3, cache_key: "https://www.example.test/gallery/photo.jpg" },
      ],
      offset: 0, limit: 500, next_offset: 3, has_more: false, total: 3,
    }),
    "v1/daemon/cache/alternates": (_n, request) => {
      const url = request.url.searchParams.get("url") ?? "";
      asked.push(url);
      return url.endsWith(".jpg") ? scaled(url, 3) : scaled(url, 0.12);
    },
  });
  await openConsole(page, "pagespeed_global_admin");
  await page.getByTestId("showcase-pair-show").click();
  await expect(page.getByTestId("showcase-pair-url")).toHaveText("https://www.example.test/gallery/photo.jpg");
  await expect(page.getByTestId("showcase-pair-before")).toHaveText("Before: the original, 132 KB");
  // The photo format is tried first, and once it is large enough no other URL is read.
  expect(asked).toEqual(["/gallery/photo.jpg"]);
  expect(mock.calls("v1/daemon/cache/alternates")).toBe(1);
});

test("without a large photo, the example tries at most five images and keeps the one that saved most", async ({ page }) => {
  const hero = F.ALTERNATES_HERO.body as { alternates: Array<Record<string, unknown>> };
  const urls = Array.from({ length: 7 }, (_, i) => ({ url: `/icon-${i}.png`, hostname: "www.example.test", scheme: "https", alternate_count: 9 - i, cache_key: `https://www.example.test/icon-${i}.png` }));
  const mock = await mockAdmin(page, "pagespeed_global_admin", {
    ...publicReplies(),
    "v1/daemon/cache/urls": F.ok({ urls, offset: 0, limit: 500, next_offset: 7, has_more: false, total: 7 }),
    "v1/daemon/cache/alternates": (_n, request) => {
      const url = request.url.searchParams.get("url") ?? "";
      // icon-2 is the largest of the small ones.
      const factor = url === "/icon-2.png" ? 0.5 : 0.1;
      return F.ok({
        ...(F.ALTERNATES_HERO.body as object),
        url,
        alternates: hero.alternates.map((a) =>
          a.is_sentinel ? a : { ...a, size: Math.round((a.size as number) * factor), original_size: Math.round((a.original_size as number) * factor) },
        ),
      });
    },
  });
  await openConsole(page, "pagespeed_global_admin");
  await page.getByTestId("showcase-pair-show").click();
  await expect(page.getByTestId("showcase-pair-url")).toHaveText("https://www.example.test/icon-2.png");
  await expect(page.getByTestId("showcase-pair-note")).toContainText(": an image in the cache, beside one of its optimized copies (a WebP or JPEG copy where there is one).");
  expect(mock.calls("v1/daemon/cache/alternates")).toBe(5);
});

// Right after a start: 5 B of 40.0 KB since the web server started 20 min ago, while the
// statistics log holds a day of traffic before it (the counters start over at the start).
const JUST_STARTED = F.statsDelivered(20 * 60_000, { ...F.DELIVERED_ZERO, css_served_original_bytes: 40_960, css_served_optimized_bytes: 40_955 });
const LOGGED_DAY = (): ReturnType<typeof F.ok> => {
  const now = Date.now();
  const hour = 3_600_000;
  return F.ok({
    timestamps: [now - 25 * hour, now - 24 * hour, now - 12 * hour, now - 20 * 60_000],
    variables: {
      image_served_original_bytes: [0, 10_485_760, 104_857_600, 220_200_960],
      image_served_optimized_bytes: [0, 2_621_440, 26_214_400, 55_050_240],
      css_served_original_bytes: [0, 0, 0, 0],
      css_served_optimized_bytes: [0, 0, 0, 0],
      javascript_served_original_bytes: [0, 0, 0, 0],
      javascript_served_optimized_bytes: [0, 0, 0, 0],
    },
  });
};

test("right after a start the module's figure leads with the log's last 24 hours, says so, and the set of tiles stays put", async ({ page }) => {
  await page.clock.install();
  await mockAdmin(page, "pagespeed_global_admin", { ...publicReplies(), stats_json: JUST_STARTED, graphs: () => LOGGED_DAY() });
  await openConsole(page, "pagespeed_global_admin");
  const module = page.getByTestId("showcase-figure-module");
  await expect(module.locator(".stat-tile-value")).toHaveText("75% smaller");
  await expect(module).toContainText("of 200 MB, sizes before compression, over the last 24 hours, from the statistics log.");
  await expect(module).toContainText("Since the web server started 20 min ago: 5 B saved of 40.0 KB.");
  // Three tiles, the same three after the next reads.
  const tiles = page.getByTestId("showcase-figures").locator("section");
  await expect(tiles).toHaveCount(3);
  for (let i = 0; i < 3; i++) {
    await page.clock.runFor(16_000);
    await expect(tiles).toHaveCount(3);
  }
  // Overview's sentence leads the same way.
  await page.getByTestId("showcase-operator").click();
  await expect(page.getByTestId("health-summary")).toContainText(
    /^Working\. The module sent optimized responses 75% smaller \(\d+ MB saved\) over the last 24 hours, from the statistics log\. The web server started (about )?2\d min ago\./,
  );
});

test("right after a start without a statistics log, a near-zero figure is too early, not the headline", async ({ page }) => {
  await mockAdmin(page, "pagespeed_global_admin", { ...publicReplies(), stats_json: JUST_STARTED, graphs: F.GRAPHS_LOGGING_OFF });
  await openConsole(page, "pagespeed_global_admin");
  const module = page.getByTestId("showcase-figure-module");
  await expect(module.locator(".stat-tile-value")).toHaveText("Too early for figures");
  await expect(module).toContainText("5 B saved of 40.0 KB so far, sizes before compression, since the web server started 20 min ago.");
  await expect(page.getByTestId("showcase-figures").locator("section")).toHaveCount(3);
  await page.getByTestId("showcase-operator").click();
  await expect(page.getByTestId("health-summary")).toContainText("Working. The web server started 20 min ago. Too early for figures since then.");
});

test("the visitor view names the host behind most of the module's figure, only where the split and the figure share a window", async ({ page }) => {
  // demo.example.test saved 90% of the module's figure since the start (F.statsDelivered).
  const split = F.ok({
    per_host: true,
    hosts: [
      { host: "demo.example.test", image_served_original_bytes: 48_211_904, image_served_optimized_bytes: 11_873_402 },
      { host: "www.example.test", css_served_original_bytes: 2_403_311, css_served_optimized_bytes: 1_874_582, javascript_served_original_bytes: 9_120_448, javascript_served_optimized_bytes: 5_654_677 },
    ],
    other: { hosts: 0 },
  });
  await mockAdmin(page, "pagespeed_global_admin", { ...publicReplies(), savings_by_host: split });
  await openConsole(page, "pagespeed_global_admin");
  await expect(page.getByTestId("showcase-figure-module-note")).toHaveText("Mostly demo.example.test (90%).");
  // Right after a start the tile leads with the log's last 24 hours: the split since the start is not under it.
  await mockAdmin(page, "pagespeed_global_admin", { ...publicReplies(), stats_json: JUST_STARTED, graphs: () => LOGGED_DAY(), savings_by_host: split });
  await page.reload();
  await expect(page.getByTestId("showcase-figure-module")).toContainText("over the last 24 hours");
  await expect(page.getByTestId("showcase-figure-module-note")).toHaveCount(0);
});

test("on the visitor view a figure 100x the one read with the split names no host", async ({ page }) => {
  await page.clock.install();
  const split = F.ok({
    per_host: true,
    hosts: [
      { host: "demo.example.test", image_served_original_bytes: 48_211_904, image_served_optimized_bytes: 11_873_402 },
      { host: "www.example.test", css_served_original_bytes: 2_403_311, css_served_optimized_bytes: 1_874_582, javascript_served_original_bytes: 9_120_448, javascript_served_optimized_bytes: 5_654_677 },
    ],
    other: { hosts: 0 },
  });
  // A burst from a host the split does not hold, at the next read.
  const burst = (call: number) => (call === 0 ? {} : { image_served_original_bytes: 6_000_000_000, image_served_optimized_bytes: 600_000_000 });
  await mockAdmin(page, "pagespeed_global_admin", { ...publicReplies(), stats_json: F.statsDelivered(26 * 3_600_000, burst), savings_by_host: split });
  await openConsole(page, "pagespeed_global_admin");
  await expect(page.getByTestId("showcase-figure-module-note")).toHaveText("Mostly demo.example.test (90%).");
  await page.clock.runFor(16_000);
  await expect(page.getByTestId("showcase-figure-module")).toContainText("GB");
  await expect(page.getByTestId("showcase-figure-module-note")).toHaveCount(0);
});

test("a server whose HTML cache answers pages leads with that share and how quickly", async ({ page }) => {
  const HTML = {
    daemon_html_agent_class_c1: 60_000, daemon_html_agent_class_c4: 45_434,
    daemon_html_lookup_served_agent: 20_000, daemon_html_lookup_served_browser: 21_166, daemon_html_lookup_miss_browser: 9_000,
  };
  const asked: string[] = [];
  page.on("request", (r) => {
    const u = new URL(r.url());
    if (u.pathname.endsWith("/histograms")) asked.push(u.searchParams.get("names") ?? "");
  });
  const speed = (name: string, fast: number, slow: number) => ({
    name, count: fast + slow, buckets: [{ start: 0, limit: 100_000, count: fast }, { start: 100_000, limit: 200_000, count: slow }],
  });
  const serve = (histograms: Responder) =>
    mockAdmin(page, "pagespeed_global_admin", { ...publicReplies(), stats_json: F.statsDelivered(26 * 3_600_000, HTML), histograms });
  await serve(F.ok({ histograms: [speed("daemon_html_latency_served_agent_us", 970, 30), speed("daemon_html_latency_served_browser_us", 990, 10)] }));
  await openConsole(page, "pagespeed_global_admin");
  const tile = page.getByTestId("showcase-figure-html");
  await expect(tile).toContainText("HTML pages served from the cache (experimental)");
  await expect(tile.locator(".stat-tile-value")).toHaveText("39%");
  await expect(tile).toContainText("41,166 of 105,434 pages answered, since the web server started");
  await expect(page.getByTestId("showcase-figure-html-note")).toHaveText("98% of pages served from the cache were ready in under 100 ms.");
  // One small read: the two histograms of pages served.
  expect(asked).toEqual(["daemon_html_latency_served_agent_us,daemon_html_latency_served_browser_us"]);
  // Without the histograms the share stands alone.
  await serve({ status: 404, body: { error: "no" } });
  await page.reload();
  await expect(tile.locator(".stat-tile-value")).toHaveText("39%");
  await expect(page.getByTestId("showcase-figure-html-note")).toHaveCount(0);
});

test("few bytes after many pages: little left to save, on the visitor view and on Overview", async ({ page }) => {
  const pages = { ...FEW_BYTES, total_rewrite_count: 1_159 };
  await mockAdmin(page, "pagespeed_global_admin", { ...publicReplies(), stats_json: F.statsDelivered(10 * 3_600_000, pages), graphs: F.GRAPHS_LOGGING_OFF });
  await openConsole(page, "pagespeed_global_admin");
  const module = page.getByTestId("showcase-figure-module");
  await expect(module.locator(".stat-tile-value")).toHaveText("Little left to save");
  await expect(module).toContainText("The files the module sent were already almost as small as it can make them. 5 B saved of 40.0 KB so far,");
  await page.getByTestId("showcase-operator").click();
  await expect(page.getByTestId("health-summary")).toContainText(
    "Working. The web server started 10 h ago. Little left to save: the files the module sent were already almost as small as it can make them.",
  );
  await expect(page.locator("main")).not.toContainText("ot enough traffic");
  // An image host that is not authorized is something to act on: both pages name it instead.
  const held = { ...pages, resource_url_domain_rejections: 12 };
  await mockAdmin(page, "pagespeed_global_admin", { ...publicReplies(), stats_json: F.statsDelivered(10 * 3_600_000, held), graphs: F.GRAPHS_LOGGING_OFF });
  await openConsole(page, "pagespeed_global_admin", "#/showcase");
  await page.reload();
  await expect(module.locator(".stat-tile-value")).toHaveText("Little saved so far");
  await expect(module).toContainText("Holding savings back: Domain not authorized (12).");
  await page.getByTestId("showcase-operator").click();
  await expect(page.getByTestId("health-summary")).toContainText("Little saved so far. Optional tuning may save more: Domain not authorized (12).");
  await expect(page.locator("main")).not.toContainText("ittle left to save");
});

test("answers from the optimizer's cache without a size are not called nothing sent, on any page", async ({ page }) => {
  const unsized = { ...F.DELIVERED_ZERO, css_served_original_bytes: 40_960_000, css_served_optimized_bytes: 10_240_000, ipro_daemon_served: 3_122 };
  await mockAdmin(page, "pagespeed_global_admin", { ...publicReplies(), stats_json: F.statsDelivered(10 * 3_600_000, unsized), graphs: F.GRAPHS_LOGGING_OFF });
  await openConsole(page, "pagespeed_global_admin");
  const UNKNOWN = "Sizes not known: 3,122 answers were sent from the optimizer's cache, none with a size to compare.";
  await expect(page.getByTestId("showcase-figure-optimizer")).toContainText(UNKNOWN);
  await page.getByTestId("showcase-operator").click();
  await expect(page.getByTestId("cache-bytes-saved")).toContainText(UNKNOWN);
  await page.goto(page.url().replace(/#.*$/, "#/savings"));
  const empty = page.getByTestId("ledger-empty-optimizer-cache");
  await expect(empty).toHaveText(UNKNOWN);
  // On a phone it starts where the row's name does.
  await page.setViewportSize({ width: 390, height: 844 });
  const lefts = await empty.evaluate((el) => {
    const range = document.createRange();
    range.selectNodeContents(el);
    return [range.getBoundingClientRect().left, el.closest("tr")!.querySelector(".ledger-name")!.getBoundingClientRect().left];
  });
  expect(Math.abs(lefts[0] - lefts[1])).toBeLessThanOrEqual(2);
  await expect(page.locator("main")).not.toContainText("Nothing sent from the optimizer's cache yet");
});

// 5 B of 40.0 KB since the start: a figure near zero.
const FEW_BYTES = { ...F.DELIVERED_ZERO, total_rewrite_count: 40, css_served_original_bytes: 40_960, css_served_optimized_bytes: 40_955 };

test("while the statistics log has not answered, a near-zero figure is not the headline: the tile and the sentence say they are reading it", async ({ page }) => {
  await mockAdmin(
    page,
    "pagespeed_global_admin",
    { ...publicReplies(), stats_json: F.statsDelivered(5 * 3_600_000, FEW_BYTES), graphs: () => LOGGED_DAY() },
    { delayMs: { graphs: 2_500 } },
  );
  await openConsole(page, "pagespeed_global_admin");
  const module = page.getByTestId("showcase-figure-module");
  await expect(module.locator(".stat-tile-value")).toHaveText("Reading…");
  await expect(module).toContainText("Reading the statistics log for the last 24 hours.");
  await expect(module).not.toContainText("under 1% smaller");
  // Then the log's day leads.
  await expect(module.locator(".stat-tile-value")).toHaveText("75% smaller");
  await page.getByTestId("showcase-operator").click();
  await expect(page.getByTestId("health-summary")).toContainText("Working. The web server started 5 h ago. Reading the statistics log for the last 24 hours.");
});

test("without a statistics log, a figure over too few bytes past 30 min is not enough traffic yet, never under 1% smaller", async ({ page }) => {
  await mockAdmin(page, "pagespeed_global_admin", { ...publicReplies(), stats_json: F.statsDelivered(5 * 3_600_000, FEW_BYTES), graphs: F.GRAPHS_LOGGING_OFF });
  await openConsole(page, "pagespeed_global_admin");
  const module = page.getByTestId("showcase-figure-module");
  await expect(module.locator(".stat-tile-value")).toHaveText("Not enough traffic yet");
  await expect(module).toContainText("Too few bytes to show a saving: 5 B saved of 40.0 KB so far, sizes before compression, since the web server started 5 h ago.");
  await page.getByTestId("showcase-operator").click();
  await expect(page.getByTestId("health-summary")).toContainText("Working. The web server started 5 h ago. Not enough traffic yet to show a saving.");
  await expect(page.getByTestId("health-summary")).not.toContainText("under 1%");
});

test("a log day that is itself near zero is not the headline", async ({ page }) => {
  // 10 KB saved of 200 MB over the day: under 1% smaller.
  const flatDay = (): ReturnType<typeof F.ok> => {
    const now = Date.now();
    const hour = 3_600_000;
    return F.ok({
      timestamps: [now - 25 * hour, now - 24 * hour, now - 12 * hour, now - 20 * 60_000],
      variables: {
        image_served_original_bytes: [0, 10_000_000, 100_000_000, 210_000_000],
        image_served_optimized_bytes: [0, 10_000_000, 99_995_000, 209_990_000],
        css_served_original_bytes: [0, 0, 0, 0],
        css_served_optimized_bytes: [0, 0, 0, 0],
        javascript_served_original_bytes: [0, 0, 0, 0],
        javascript_served_optimized_bytes: [0, 0, 0, 0],
      },
    });
  };
  await mockAdmin(page, "pagespeed_global_admin", { ...publicReplies(), stats_json: F.statsDelivered(12 * 60_000, FEW_BYTES), graphs: () => flatDay() });
  await openConsole(page, "pagespeed_global_admin");
  const module = page.getByTestId("showcase-figure-module");
  await expect(module.locator(".stat-tile-value")).toHaveText("Too early for figures");
  await expect(module).not.toContainText("over the last 24 hours");
});

// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.

// How the console refreshes: back-off, hidden tabs, busy answers, shared
// reads and range changes. Self-contained (support/mock-admin.ts); run after
// build.sh.

import { expect, test, type Page } from "@playwright/test";
import * as F from "./support/fixtures";
import { NETWORK_ERROR, mockAdmin, openConsole } from "./support/mock-admin";

test.use({ locale: "en-US", timezoneId: "UTC" });

/** Let the page handle replies it already has (real time; the page clock may be paused). */
const settle = (page: Page) => page.waitForTimeout(150);

const HTML_CACHE_CONFIG = "Version: 14: on\n\nOptions\n  DaemonHtmlCache (dhc)   serve-variants\n";
const HTML_CACHE_ON = F.ok({ config: HTML_CACHE_CONFIG, effective_config: HTML_CACHE_CONFIG });
const ARMED = F.ok({ available: true, persisted: true, state: "armed", mode: "serve-variants", unreadable: false, write_pending: false });

async function runFor(page: Page, ms: number) {
  for (let t = 0; t < ms; t += 5_000) {
    await page.clock.runFor(5_000);
    await settle(page);
  }
}

async function setHidden(page: Page, hidden: boolean) {
  await page.evaluate((h) => {
    Object.defineProperty(document, "visibilityState", { configurable: true, get: () => (h ? "hidden" : "visible") });
    document.dispatchEvent(new Event("visibilitychange"));
  }, hidden);
}

test.describe("Polling", () => {
  test("a failing page backs off instead of retrying every five seconds", async ({ page }) => {
    await page.clock.install();
    let failing = true;
    const mock = await mockAdmin(page, "pagespeed_admin", {
      config: F.CONFIG_VHOST,
      stats_json: () => (failing ? F.MODULE_FAILURE : F.STATS_VHOST),
    });
    await openConsole(page, "pagespeed_admin", "#/statistics");
    await expect(page.getByRole("alert")).toContainText("Could not load the statistics.");
    // Two minutes: a fixed five-second cadence would ask 25 times; backing
    // off (5, 10, 20, 40, 60 s) asks 5 times.
    await runFor(page, 120_000);
    expect(mock.calls("stats_json")).toBeGreaterThanOrEqual(4);
    expect(mock.calls("stats_json")).toBeLessThanOrEqual(7);
    // The server recovers: read again within the capped wait, then every five seconds.
    failing = false;
    await runFor(page, 60_000);
    await expect(page.getByText("css_filter_total_bytes_saved")).toBeVisible();
    // Bounds, not exact counts: the page clock also moves during the real-time settles.
    const recovered = mock.calls("stats_json");
    await runFor(page, 10_000);
    expect(mock.calls("stats_json")).toBeGreaterThanOrEqual(recovered + 1);
    expect(mock.calls("stats_json")).toBeLessThanOrEqual(recovered + 3);
  });

  test("the overview backs off while the server does not answer, and keeps its last view", async ({ page }) => {
    await page.clock.install();
    let down = false;
    const mock = await mockAdmin(page, "pagespeed_admin", {
      config: F.CONFIG_VHOST,
      stats_json: () => (down ? NETWORK_ERROR : F.STATS_VHOST),
      "v1/daemon/health": () => (down ? NETWORK_ERROR : F.HEALTH_OK),
      "v1/daemon/stats": () => (down ? NETWORK_ERROR : F.DAEMON_STATS),
    });
    await openConsole(page, "pagespeed_admin");
    await expect(page.getByTestId("module-bytes-saved")).toBeVisible();
    down = true;
    const before = mock.calls("stats_json");
    // Two minutes: at a fixed cadence 24 samples; backing off, about 5.
    await runFor(page, 120_000);
    const asked = mock.calls("stats_json") - before;
    expect(asked).toBeGreaterThanOrEqual(3);
    expect(asked).toBeLessThanOrEqual(7);
    await expect(page.getByTestId("module-bytes-saved")).toBeVisible();
    // The last view stays, marked as what it is.
    await expect(page.getByTestId("optimizer-state")).toHaveText(/^Running\s*Last known state$/);
  });

  test("the savings page reads the message log only for the findings, at most twice in 30 s", async ({ page }) => {
    await page.clock.install();
    const mock = await mockAdmin(page, "pagespeed_admin", F.allReplies());
    await openConsole(page, "pagespeed_admin", "#/savings");
    await expect(page.getByRole("heading", { level: 1, name: "Savings" })).toBeVisible();
    await expect(page.getByText(/^updated /)).toBeVisible();
    const before = mock.calls("stats_json");
    await runFor(page, 30_000);
    // It kept sampling the figures it shows...
    expect(mock.calls("stats_json")).toBeGreaterThanOrEqual(before + 4);
    expect(mock.calls("v1/daemon/stats")).toBeGreaterThanOrEqual(4);
    // ...and the log it never shows only as the console's findings read, which
    // reuses the figures the page just read.
    expect(mock.calls("message_history")).toBeLessThanOrEqual(2);
  });

  test("the Overview's poll is the findings poll: nothing reads beside it", async ({ page }) => {
    await page.clock.install();
    const mock = await mockAdmin(page, "pagespeed_admin", F.allReplies());
    await openConsole(page, "pagespeed_admin");
    await expect(page.getByTestId("module-card")).toBeVisible();
    const stats = mock.calls("stats_json");
    const log = mock.calls("message_history");
    await runFor(page, 60_000);
    // One read per leaf per 5 s sample, and no other reader but the
    // statistics log's one read for the last-day and last-week line.
    expect(mock.calls("stats_json") - stats).toBeLessThanOrEqual(13);
    expect(mock.calls("message_history") - log).toBe(mock.calls("stats_json") - stats);
    expect(mock.calls("graphs")).toBe(1);
    // That read comes again after 15 minutes, not sooner.
    await page.clock.runFor(13 * 60_000);
    await settle(page);
    expect(mock.calls("graphs")).toBe(1);
    await page.clock.runFor(2 * 60_000);
    await expect.poll(() => mock.calls("graphs")).toBe(2);
  });

  test("off the Overview the findings cost at most one read per leaf every 30 s", async ({ page }) => {
    await page.clock.install();
    const mock = await mockAdmin(page, "pagespeed_admin", F.allReplies());
    await openConsole(page, "pagespeed_admin", "#/logs");
    await expect(page.getByRole("heading", { level: 1 })).toBeVisible();
    await settle(page);
    const stats = mock.calls("stats_json");
    const health = mock.calls("v1/daemon/health");
    await runFor(page, 60_000);
    expect(mock.calls("stats_json") - stats).toBeLessThanOrEqual(2);
    expect(mock.calls("v1/daemon/health") - health).toBeLessThanOrEqual(2);
  });

  test("off the Overview every leaf the findings read costs at most one read per 30 s", async ({ page }) => {
    await page.clock.install();
    const mock = await mockAdmin(page, "pagespeed_admin", { ...F.allReplies(), config: HTML_CACHE_ON, html_cache_breaker: ARMED });
    // About reads none of these leaves itself: every read below is the findings'.
    await openConsole(page, "pagespeed_admin", "#/about");
    await expect(page.getByRole("heading", { level: 1 })).toBeVisible();
    await settle(page);
    const leaves = ["stats_json", "v1/daemon/health", "v1/daemon/stats", "message_history", "html_cache_breaker"] as const;
    const before = leaves.map((leaf) => mock.calls(leaf));
    await runFor(page, 60_000);
    leaves.forEach((leaf, i) => expect(mock.calls(leaf) - before[i], leaf).toBeLessThanOrEqual(2));
    expect(mock.calls("html_cache_breaker") - before[4]).toBeGreaterThanOrEqual(1);
  });

  test("on the Overview the breaker is read at most once per 30 s", async ({ page }) => {
    await page.clock.install();
    const mock = await mockAdmin(page, "pagespeed_admin", { ...F.allReplies(), config: HTML_CACHE_ON, html_cache_breaker: ARMED });
    await openConsole(page, "pagespeed_admin");
    await expect(page.getByTestId("module-card")).toBeVisible();
    await settle(page);
    const breaker = mock.calls("html_cache_breaker");
    const stats = mock.calls("stats_json");
    await runFor(page, 60_000);
    // Twelve samples, two breaker reads.
    expect(mock.calls("stats_json") - stats).toBeGreaterThanOrEqual(10);
    expect(mock.calls("html_cache_breaker") - breaker).toBeLessThanOrEqual(2);
  });

  test("a URL's page reads the module's counters once per poll, and looks an original URL up once", async ({ page }) => {
    await page.clock.install();
    const lookups: string[] = [];
    const mock = await mockAdmin(page, "pagespeed_global_admin", {
      ...F.allReplies(),
      config: F.CONFIG_GLOBAL,
      "v1/daemon/cache/alternates": F.ALTERNATES_HERO,
      "v1/daemon/cache/content": F.CONTENT_HERO,
      cache: (_n, request) => {
        if (!request.url.searchParams.has("url")) return F.CACHE_STRUCTURE;
        lookups.push(request.url.searchParams.get("url") ?? "");
        return F.ok({ value: "Unable to decode resource." });
      },
    });
    await openConsole(page, "pagespeed_global_admin", "#/urls/detail?url=%2Fhero.png&host=www.example.test&scheme=https");
    await expect(page.getByTestId("url-verdict")).toBeVisible();
    await settle(page);
    const stats = mock.calls("stats_json");
    await runFor(page, 60_000);
    // The page polls every 30 s; the findings share its read.
    expect(mock.calls("stats_json") - stats).toBeLessThanOrEqual(3);
    expect(mock.calls("stats_json") - stats).toBeGreaterThanOrEqual(2);
    // The module's lookup answers only for rewritten URLs: an original URL is asked once.
    expect(lookups).toHaveLength(1);
  });

  test("a URL with no record asks the optimizer once, not on every poll, until Refresh", async ({ page }) => {
    await page.clock.install();
    const mock = await mockAdmin(page, "pagespeed_global_admin", {
      ...F.allReplies(),
      config: F.CONFIG_GLOBAL,
      "v1/daemon/cache/alternates": F.ALTERNATES_NOT_IN_INDEX,
      "v1/daemon/cache/urls": F.urlsByHost([]),
    });
    await openConsole(page, "pagespeed_global_admin", "#/urls/detail?url=%2Fnever.png&host=www.example.test&scheme=https");
    await expect(page.getByTestId("url-verdict")).toHaveText(/^No record found\./);
    await settle(page);
    expect(mock.calls("v1/daemon/cache/alternates")).toBe(1);
    await expect(page.getByTestId("url-miss-kept")).toHaveCount(0);
    const stats = mock.calls("stats_json");
    await runFor(page, 30_000);
    // The rest of the page keeps refreshing; the miss is kept for one poll, and the page says so.
    expect(mock.calls("stats_json")).toBeGreaterThan(stats);
    expect(mock.calls("v1/daemon/cache/alternates")).toBe(1);
    await expect(page.getByTestId("url-miss-kept")).toContainText("The optimizer was last asked for this record at");
    await expect(page.getByTestId("url-miss-kept")).toContainText("Refresh asks now");
    // The poll after that asks again, so a kept miss is never more than a minute old.
    await runFor(page, 30_000);
    expect(mock.calls("v1/daemon/cache/alternates")).toBe(2);
    await expect(page.getByTestId("url-miss-kept")).toHaveCount(0);
    await page.getByRole("button", { name: "Refresh", exact: true }).click();
    await expect.poll(() => mock.calls("v1/daemon/cache/alternates")).toBe(3);
  });

  test("a kept miss is dropped as soon as the cooldown list shows the optimizer at work on the URL", async ({ page }) => {
    await page.clock.install();
    let cooldownPolls = 0;
    const mock = await mockAdmin(page, "pagespeed_global_admin", {
      ...F.allReplies(),
      config: F.CONFIG_GLOBAL,
      "v1/daemon/cache/alternates": (call) => (call === 0 ? F.ALTERNATES_NOT_IN_INDEX : F.ALTERNATES_HERO),
      "v1/daemon/cooldowns": () => {
        cooldownPolls += 1;
        return F.ok({
          cooldowns:
            cooldownPolls === 2
              ? [{ url: "/hero.png", hostname: "www.example.test", scheme: "https", reason: "processing", remaining_seconds: 5 }]
              : [],
        });
      },
      "v1/daemon/cache/urls": F.urlsByHost([]),
    });
    await openConsole(page, "pagespeed_global_admin", "#/urls/detail?url=%2Fhero.png&host=www.example.test&scheme=https");
    await expect(page.getByTestId("url-verdict")).toHaveText(/^No record found\./);
    await settle(page);
    // The next poll sees the URL in the cooldown list: the record is asked for in that poll, not kept as "no record".
    await runFor(page, 30_000);
    await expect.poll(() => mock.calls("v1/daemon/cache/alternates")).toBe(2);
    await expect(page.getByTestId("url-verdict")).not.toHaveText(/^No record/);
    await runFor(page, 30_000);
    await expect(page.getByTestId("url-verdict")).not.toHaveText(/^No record/);
    await expect(page.getByTestId("url-miss-kept")).toHaveCount(0);
  });

  test("a kept miss is dropped as soon as the module's lookup holds a current result for the URL", async ({ page }) => {
    await page.clock.install();
    let lookups = 0;
    // Looked up with the settings of the URL's own host, so the answer counts.
    const site = "www.example.test";
    const notCurrent = F.ok({ site, value: "Metadata cache key:rname/ic_QJ3kP/https://www.example.test/hero.png@x@_\ncache_ok:false\n" });
    const mock = await mockAdmin(page, "pagespeed_global_admin", {
      ...F.allReplies(),
      config: F.CONFIG_GLOBAL,
      cache: (_call, request) => {
        if (!request.url.searchParams.has("url")) return F.CACHE_STRUCTURE;
        lookups += 1;
        return lookups === 1 ? notCurrent : F.ok({ ...(F.LOOKUP_CURRENT.body as object), site });
      },
      "v1/daemon/cache/alternates": (call) => (call === 0 ? F.ALTERNATES_NOT_IN_INDEX : F.ALTERNATES_HERO),
      "v1/daemon/cooldowns": F.ok({ cooldowns: [] }),
      "v1/daemon/cache/urls": F.urlsByHost([]),
    });
    await openConsole(page, "pagespeed_global_admin", "#/urls/detail?url=%2Fhero.png&host=www.example.test&scheme=https");
    await expect(page.getByTestId("url-verdict")).toHaveText(/^No record found\./);
    await settle(page);
    // The next poll's lookup holds a current result: the record is asked for in that poll, not kept as "no record".
    await runFor(page, 30_000);
    await expect.poll(() => mock.calls("v1/daemon/cache/alternates")).toBe(2);
    await expect(page.getByTestId("url-verdict")).not.toHaveText(/^No record/);
    await expect(page.getByTestId("url-miss-kept")).toHaveCount(0);
  });

  test("a URL the index listed is asked for on every poll after a miss", async ({ page }) => {
    await page.clock.install();
    const mock = await mockAdmin(page, "pagespeed_global_admin", {
      ...F.allReplies(),
      config: F.CONFIG_GLOBAL,
      "v1/daemon/cache/alternates": F.ALTERNATES_NOT_IN_INDEX,
      "v1/daemon/cache/urls": F.urlsByHost([]),
    });
    await openConsole(page, "pagespeed_global_admin", "#/urls/detail?url=%2Fnever.png&host=www.example.test&scheme=https&from=index");
    await expect(page.getByTestId("url-verdict")).toHaveText(/^No record returned\./);
    await settle(page);
    await runFor(page, 30_000);
    expect(mock.calls("v1/daemon/cache/alternates")).toBe(2);
    await expect(page.getByTestId("url-miss-kept")).toHaveCount(0);
  });

  test("a hidden tab makes no requests and refreshes at once when shown", async ({ page }) => {
    await page.clock.install();
    const mock = await mockAdmin(page, "pagespeed_admin", { config: F.CONFIG_VHOST, stats_json: F.STATS_VHOST });
    await openConsole(page, "pagespeed_admin", "#/statistics");
    await expect(page.getByText("css_filter_total_bytes_saved")).toBeVisible();
    await setHidden(page, true);
    const before = mock.calls("stats_json");
    await runFor(page, 60_000);
    expect(mock.calls("stats_json")).toBe(before);
    await setHidden(page, false);
    await expect.poll(() => mock.calls("stats_json")).toBeGreaterThanOrEqual(before + 1);
  });

  test("the HTML cache page reads every 15 s, its latency card every 60 s", async ({ page }) => {
    const config = "Version: 15: on\n\nOptions\n  DaemonHtmlCache (dhc)   serve-cached-html\n";
    const base = F.STATS_VHOST.body as { variables: Record<string, number> };
    await page.clock.install();
    const mock = await mockAdmin(page, "pagespeed_admin", {
      ...F.allReplies(),
      config: F.ok({ config, effective_config: config }),
      stats_json: F.ok({ ...base, variables: { ...base.variables, daemon_html_stored: 4, daemon_html_latency_since_ms: Date.now() - 3_600_000 } }),
      histograms: F.ok({ histograms: [] }),
    });
    await openConsole(page, "pagespeed_admin", "#/html-cache");
    await expect(page.getByTestId("html-cache-lead")).toBeVisible();
    await settle(page);
    const breaker = mock.calls("html_cache_breaker");
    const histograms = mock.calls("histograms");
    await runFor(page, 60_000);
    // Bounds, not exact counts: the page clock also moves during the real-time settles.
    expect(mock.calls("html_cache_breaker") - breaker).toBeGreaterThanOrEqual(3);
    expect(mock.calls("html_cache_breaker") - breaker).toBeLessThanOrEqual(5);
    expect(mock.calls("histograms") - histograms).toBeGreaterThanOrEqual(1);
    expect(mock.calls("histograms") - histograms).toBeLessThanOrEqual(2);
  });

  test("another tab's busy read is invisible on the optimizer's Cache panel", async ({ page }) => {
    let busy = false;
    await mockAdmin(page, "pagespeed_admin", {
      config: F.CONFIG_VHOST,
      "v1/daemon/stats": () => (busy ? F.BUSY : F.DAEMON_STATS),
    });
    await openConsole(page, "pagespeed_admin", "#/daemon/cache");
    await expect(page.getByText("Cache entries")).toBeVisible();
    busy = true;
    await Promise.all([
      page.waitForResponse((r) => r.url().endsWith("/v1/daemon/stats") && r.status() === 429),
      page.getByRole("button", { name: "Refresh", exact: true }).click(),
    ]);
    await settle(page);
    await expect(page.getByTestId("refresh-notice")).toHaveCount(0);
    await expect(page.getByText("Cache entries")).toBeVisible();
  });

  test("a busy first read retries within a second", async ({ page }) => {
    await mockAdmin(page, "pagespeed_admin", {
      config: F.CONFIG_VHOST,
      "v1/daemon/stats": (n) => (n === 0 ? F.BUSY : F.DAEMON_STATS),
    });
    await openConsole(page, "pagespeed_admin", "#/daemon/cache");
    await expect(page.getByText("Cache entries")).toBeVisible({ timeout: 3_000 });
    await expect(page.getByTestId("daemon-unreachable")).toHaveCount(0);
  });

  test("moving from the overview to the optimizer's Cache panel mid-read shares the read", async ({ page }) => {
    const mock = await mockAdmin(
      page,
      "pagespeed_admin",
      {
        config: F.CONFIG_VHOST,
        stats_json: F.STATS_VHOST,
        "v1/daemon/health": F.HEALTH_OK,
        "v1/daemon/stats": F.DAEMON_STATS,
      },
      { delayMs: { "v1/daemon/stats": 1_500 }, oneInFlight: true },
    );
    await openConsole(page, "pagespeed_admin");
    await expect.poll(() => mock.calls("v1/daemon/stats")).toBe(1);
    await page.locator(".nav-item", { hasText: /^Optimizer$/ }).click();
    await page.getByRole("tab", { name: "Optimizer's cache" }).click();
    await expect(page.getByText("Cache entries")).toBeVisible();
    expect(mock.busyReplies("v1/daemon/stats")).toBe(0);
    expect(mock.calls("v1/daemon/stats")).toBe(1);
  });

  test("Refresh during a pending read makes no second request", async ({ page }) => {
    const mock = await mockAdmin(
      page,
      "pagespeed_admin",
      { config: F.CONFIG_VHOST, stats_json: F.STATS_VHOST },
      { delayMs: { stats_json: 1_000 } },
    );
    await openConsole(page, "pagespeed_admin", "#/statistics");
    await expect(page.getByText("css_filter_total_bytes_saved")).toBeVisible();
    const before = mock.calls("stats_json");
    const refresh = page.getByRole("button", { name: "Refresh", exact: true });
    await refresh.click();
    await refresh.click();
    await refresh.click();
    await page.waitForTimeout(1_500);
    expect(mock.calls("stats_json")).toBe(before + 1);
  });

  test("a fresh browser refreshes by itself; a pause holds on other pages and after a reload", async ({ page }) => {
    await page.clock.install();
    const mock = await mockAdmin(page, "pagespeed_admin", F.allReplies());
    await openConsole(page, "pagespeed_admin", "#/statistics");
    const toggle = page.getByRole("button", { name: /^Auto-refresh · \d+ s$/ });
    await expect(toggle).toHaveAttribute("aria-pressed", "true");
    await expect(toggle).toContainText("Auto-refresh on");
    await toggle.click();
    await expect(toggle).toHaveAttribute("aria-pressed", "false");
    await expect(toggle).toContainText("Auto-refresh off");

    // Another page: read once, then nothing by itself.
    await page.evaluate(() => (location.hash = "#/overview"));
    await expect(page.getByRole("heading", { level: 1, name: "Overview" })).toBeVisible();
    await expect(toggle).toHaveAttribute("aria-pressed", "false");
    await settle(page);
    const onOverview = mock.calls("stats_json");
    await runFor(page, 20_000);
    expect(mock.calls("stats_json")).toBe(onOverview);

    // A reload keeps the pause; Refresh still reads.
    await page.reload();
    await expect(page.getByRole("heading", { level: 1, name: "Overview" })).toBeVisible();
    await expect(toggle).toHaveAttribute("aria-pressed", "false");
    await expect(page.getByTestId("page-updated")).toHaveText(/^paused · /);
    await settle(page);
    const reloaded = mock.calls("stats_json");
    await runFor(page, 20_000);
    expect(mock.calls("stats_json")).toBe(reloaded);
    await page.getByRole("button", { name: "Refresh", exact: true }).click();
    await expect.poll(() => mock.calls("stats_json")).toBe(reloaded + 1);

    // On again: it reads at once and keeps reading, also after a reload.
    await toggle.click();
    await expect(toggle).toHaveAttribute("aria-pressed", "true");
    await page.reload();
    await expect(toggle).toHaveAttribute("aria-pressed", "true");
    await settle(page);
    const resumed = mock.calls("stats_json");
    await runFor(page, 20_000);
    expect(mock.calls("stats_json")).toBeGreaterThan(resumed);
  });

  test("changing the range while a read is pending shows only the new range", async ({ page }) => {
    const spans: number[] = [];
    page.on("request", (r) => {
      const u = new URL(r.url());
      if (u.pathname.endsWith("/graphs")) {
        spans.push(Number(u.searchParams.get("end_time")) - Number(u.searchParams.get("start_time")));
      }
    });
    const mock = await mockAdmin(
      page,
      "pagespeed_admin",
      { config: F.CONFIG_VHOST, stats_json: F.STATS_VHOST, graphs: (n) => F.graphsReply([`range_${n}`]) },
      { delayMs: { graphs: 800 } },
    );
    await openConsole(page, "pagespeed_admin", "#/graphs?counters=all");
    // The first read asks for the widest range (the page then starts on the
    // narrowest that holds the history). (The card's heading names the
    // graph; the chart's text summary repeats it.)
    await expect(page.getByRole("heading", { name: "range_0" })).toBeVisible();
    await page.getByLabel("Time range").selectOption("360");
    // The history is asked for after the statistics answer, so wait for that
    // request: a second choice before it leaves would replace the first one.
    // The 360-minute answer is held for 800 ms while the range changes again.
    await expect.poll(() => mock.calls("graphs")).toBe(2);
    await page.getByLabel("Time range").selectOption("1440");
    await expect(page.getByRole("heading", { name: "range_2" })).toBeVisible();
    await expect(page.getByRole("heading", { name: "range_1" })).toHaveCount(0);
    expect(mock.calls("graphs")).toBe(3);
    expect(spans).toEqual([10080 * 60 * 1000, 360 * 60 * 1000, 1440 * 60 * 1000]);
  });

  test("Cache, Storage keeps its data when a refresh fails", async ({ page }) => {
    await page.clock.install();
    await mockAdmin(page, "pagespeed_admin", {
      config: F.CONFIG_VHOST,
      cache: (n) => (n === 0 ? F.CACHE_STRUCTURE : F.MODULE_FAILURE),
    });
    await openConsole(page, "pagespeed_admin", "#/caches?view=storage");
    await page.getByTestId("cache-structure").locator("summary").click();
    await expect(page.getByRole("heading", { name: "HTTP cache" })).toBeVisible();
    await runFor(page, 30_000);
    // An open disclosure stays open across a failed refresh.
    await expect(page.getByTestId("refresh-notice")).toBeVisible();
    await expect(page.getByRole("heading", { name: "HTTP cache" })).toBeVisible();
  });
});

test.describe("Cache reads", () => {
  test("Summary reads the statistics twice a minute and never the cache listing or the histograms; Storage reads the listing twice and the histograms once", async ({ page }) => {
    await page.clock.install();
    const mock = await mockAdmin(page, "pagespeed_admin", {
      ...F.allReplies(),
      config: F.CONFIG_VHOST,
      cache: F.CACHE_STRUCTURE_PURGE_ON,
      histograms: F.ok({ histograms: [] }),
    });
    // The cache listing is /cache with no query (a purge-set read is /cache?purge_set).
    let listings = 0;
    page.on("request", (r) => {
      const u = new URL(r.url());
      if (u.pathname.endsWith("/cache") && u.search === "") listings++;
    });
    await openConsole(page, "pagespeed_admin", "#/caches");
    await expect(page.getByTestId("cache-answered-table")).toBeVisible();
    await settle(page);
    const stats = mock.calls("stats_json");
    await runFor(page, 60_000);
    expect(mock.calls("stats_json") - stats).toBeGreaterThanOrEqual(1);
    expect(mock.calls("stats_json") - stats).toBeLessThanOrEqual(3);
    expect(listings).toBe(0);
    expect(mock.calls("histograms")).toBe(0);
    await page.getByRole("tab", { name: "Storage" }).click();
    await expect(page.getByTestId("storage-table")).toBeVisible();
    await settle(page);
    const cache = listings;
    const histograms = mock.calls("histograms");
    await runFor(page, 60_000);
    expect(listings - cache).toBeGreaterThanOrEqual(1);
    expect(listings - cache).toBeLessThanOrEqual(3);
    expect(mock.calls("histograms") - histograms).toBeLessThanOrEqual(2);
  });
});

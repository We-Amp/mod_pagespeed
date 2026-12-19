// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.

// Optimizer status: health, load and cache on one page, and the retired
// optimizer pages landing on their sections. Self-contained
// (support/mock-admin.ts); run after build.sh.

import { expect, test, type Page } from "@playwright/test";
import * as F from "./support/fixtures";
import { mockAdmin, openConsole, type Leaf, type MockRequest, type Reply } from "./support/mock-admin";

test.use({ locale: "en-US", timezoneId: "UTC" });

async function ready(page: Page) {
  await expect(page.getByRole("heading", { level: 1, name: "Optimizer status" })).toBeVisible();
  await expect(page.locator("main .loading")).toHaveCount(0);
}

test("health, load and cache on one page, every leaf read once per refresh", async ({ page }) => {
  const mock = await mockAdmin(page, "pagespeed_admin", F.allReplies());
  await openConsole(page, "pagespeed_admin", "#/optimizer");
  await ready(page);
  for (const name of ["Health", "Load"]) {
    await expect(page.getByRole("heading", { level: 2, name, exact: true })).toBeVisible();
  }
  await expect(page.getByTestId("tile-optimizer-health-value")).toHaveText("Healthy, ready");
  await expect(page.getByTestId("notifications-line")).toBeVisible();
  // A switch reads as a state: one row of the health grid; its details under their own heading.
  await expect(page.getByTestId("browser-analysis-state").locator("td")).toHaveText("on");
  await expect(page.getByRole("heading", { level: 3, name: "Browser analysis" })).toBeVisible();
  // Connections are shown once, under Load.
  await expect(page.getByRole("row", { name: /Connections/ })).toHaveCount(1);
  await page.getByRole("tab", { name: "Optimizer's cache" }).click();
  await expect(page.getByRole("heading", { level: 2, name: "Optimizer's cache", exact: true })).toBeVisible();
  await expect(page.getByText("Cache entries")).toBeVisible();
  await expect(page.getByRole("heading", { level: 3, name: "URLs on hold" })).toBeVisible();
  await page.getByRole("tab", { name: "Status" }).click();
  // Work queued or running is an instant value, shown once: the tile, not a row under Load.
  await expect(page.getByTestId("tile-work-in-progress-value")).toHaveText("0");
  await expect(page.getByRole("row", { name: /Work queued or running/ })).toHaveCount(0);
  await expect(page.getByRole("row", { name: /Worker threads/ }).locator("td")).toHaveText("2");
  // Load and the Work tab's Trouble table agree: the 5 refused messages are not handled.
  await expect(page.getByTestId("notifications-line")).toHaveText(
    "471 requests reported by the web server since the optimizer started: 51 handled, 415 already handled, 0 skipped, already being optimized, 5 refused.",
  );
  // The commit is on About, not here.
  await expect(page.getByRole("row", { name: /Commit/ })).toHaveCount(0);
  await page.getByRole("button", { name: "Refresh", exact: true }).click();
  await expect.poll(() => mock.calls("v1/daemon/stats")).toBeGreaterThanOrEqual(2);
  await page.waitForTimeout(300);
  expect(mock.calls("v1/daemon/health")).toBe(mock.calls("v1/daemon/stats"));
  expect(mock.calls("v1/daemon/cooldowns")).toBe(mock.calls("v1/daemon/stats"));
  await expect(page).toHaveTitle("Optimizer status — mod_pagespeed admin console");
  await expect(page.getByRole("link", { name: "Status", exact: true })).toHaveAttribute("aria-current", "page");
});

for (const [old, section, text] of [
  ["#/daemon/back-pressure", "load", "Worker threads"],
  ["#/daemon/cache", "cache", "Cache entries"],
] as const) {
  test(`${old} lands on the ${section} section`, async ({ page }) => {
    await page.setViewportSize({ width: 1280, height: 600 });
    await mockAdmin(page, "pagespeed_admin", F.allReplies());
    await openConsole(page, "pagespeed_admin", old);
    await expect(page).toHaveURL(new RegExp(`#/optimizer\\?section=${section}$`));
    await ready(page);
    await expect(page.getByText(text, { exact: true })).toBeVisible();
    await expect(page.locator(`#optimizer-${section}`)).toBeInViewport();
  });
}

for (const [address, tab] of [
  ["#/optimizer", "Status"],
  ["#/optimizer?section=health", "Status"],
  ["#/optimizer?section=load", "Status"],
  ["#/optimizer?section=cache", "Optimizer's cache"],
  ["#/daemon/status", "Status"],
  ["#/daemon/back-pressure", "Status"],
  ["#/daemon/cache", "Optimizer's cache"],
  ["#/optimizer?section=work", "Work"],
] as const) {
  test(`${address} opens the ${tab} tab`, async ({ page }) => {
    await mockAdmin(page, "pagespeed_admin", F.allReplies());
    await openConsole(page, "pagespeed_admin", address);
    await ready(page);
    await expect(page.getByRole("tab", { name: tab, exact: true })).toHaveAttribute("aria-selected", "true");
    const id = tab === "Status" ? "status" : tab === "Work" ? "work" : "cache";
    await expect(page.getByRole("tabpanel")).toHaveAttribute("aria-labelledby", `optimizer-tab-${id}`);
  });
}

test("#/daemon/status lands on the page itself", async ({ page }) => {
  await mockAdmin(page, "pagespeed_admin", F.allReplies());
  await openConsole(page, "pagespeed_admin", "#/daemon/status");
  await expect(page).toHaveURL(/#\/optimizer$/);
  await ready(page);
});

test("Back after a redirect returns to the page before it", async ({ page }) => {
  await mockAdmin(page, "pagespeed_admin", F.allReplies());
  await openConsole(page, "pagespeed_admin", "#/statistics");
  await expect(page.getByRole("heading", { level: 1, name: "Statistics" })).toBeVisible();
  await page.evaluate(() => {
    location.hash = "#/daemon/status";
  });
  await expect(page).toHaveURL(/#\/optimizer$/);
  await ready(page);
  await page.goBack();
  await expect(page).toHaveURL(/#\/statistics$/);
  await expect(page.getByRole("heading", { level: 1, name: "Statistics" })).toBeVisible();
});

test("a section link from another page moves focus to that section's heading", async ({ page }) => {
  await mockAdmin(page, "pagespeed_admin", F.allReplies());
  await openConsole(page, "pagespeed_admin", "#/statistics");
  await expect(page.getByRole("heading", { level: 1, name: "Statistics" })).toBeVisible();
  await page.evaluate(() => {
    location.hash = "#/optimizer?section=cache";
  });
  await expect(page.getByRole("heading", { level: 2, name: "Optimizer's cache", exact: true })).toBeFocused();
});

const NO_LEAF: Reply = { status: 404, body: { error: "Unknown admin page: v1/daemon" } };

for (const [name, reply, reason, title, says] of [
  ["not configured (503)", F.NOT_CONFIGURED, "not-configured", "No optimizer configured", "the module optimizes on its own"],
  ["not answering (502)", F.UNREACHABLE, "not-answering", "Optimizer not answering", "Start the optimizer service"],
  ["an optimizer that answers 503 itself", { status: 503, body: { error: "busy" } }, "did-not-answer", "Optimizer did not answer", "the next refresh tries again"],
  ["an optimizer without the endpoints (501)", F.UNSUPPORTED, "optimizer-outdated", "No optimizer status on this console", "Update the optimizer package"],
  ["a module without the endpoints (404)", NO_LEAF, "module-unsupported", "No optimizer status on this console", "does not serve the optimizer's status"],
] as [string, Reply, string, string, string][]) {
  test(`no optimizer, ${name}: one explanation in words, and no empty sections`, async ({ page }) => {
    await mockAdmin(page, "pagespeed_admin", {
      ...F.allReplies(),
      "v1/daemon/health": reply,
      "v1/daemon/stats": reply,
      "v1/daemon/cooldowns": reply,
    });
    await openConsole(page, "pagespeed_admin", "#/optimizer");
    await ready(page);
    await expect(page.getByTestId("optimizer-absent")).toHaveAttribute("data-reason", reason);
    const state = page.getByTestId("daemon-unreachable");
    await expect(state).toHaveCount(1);
    await expect(state.locator(".empty-title")).toHaveText(title);
    await expect(state).toContainText(says);
    await expect(state.locator("p")).toHaveCount(2);
    if (reason === "did-not-answer") {
      // Nothing to fix and nothing to look up: the next refresh asks again.
      await expect(state.getByRole("link")).toHaveCount(0);
      await expect(state).not.toContainText("Start the optimizer service");
    } else {
      await expect(state.getByRole("link")).toHaveAttribute("href", /^https:\/\/[a-z.]+\/docs\/[a-z-]+\/#[a-z-]+$/);
    }
    // The transport's words stay out of the page.
    await expect(page.locator("main")).not.toContainText(/HTTP \d{3}|daemon_|endpoint_unsupported|Unknown admin page/);
    // No heading with nothing under it, and no report about a cache nothing fills.
    await expect(page.locator("main h2, main h3")).toHaveCount(0);
    await expect(page.locator("#optimizer-html-cache")).toHaveCount(0);
    await expect(page.getByTestId("health-unavailable")).toHaveCount(0);
    await expect(page.getByTestId("cache-unavailable")).toHaveCount(0);
  });
}

test("leaves that disagree: the one that names a configured optimizer decides", async ({ page }) => {
  await mockAdmin(page, "pagespeed_admin", { ...F.allReplies(), "v1/daemon/health": F.UNREACHABLE, "v1/daemon/stats": NO_LEAF });
  await openConsole(page, "pagespeed_admin", "#/optimizer");
  await ready(page);
  await expect(page.getByTestId("optimizer-absent")).toHaveAttribute("data-reason", "not-answering");
});

test("the sections come back when the optimizer answers again", async ({ page }) => {
  let up = false;
  const all = F.allReplies();
  const live = (leaf: Leaf) => (call: number, request: MockRequest): Reply => {
    const answer = all[leaf]!;
    return up ? (typeof answer === "function" ? answer(call, request) : answer) : F.UNREACHABLE;
  };
  await mockAdmin(page, "pagespeed_admin", {
    ...all,
    "v1/daemon/health": live("v1/daemon/health"),
    "v1/daemon/stats": live("v1/daemon/stats"),
    "v1/daemon/cooldowns": live("v1/daemon/cooldowns"),
  });
  await openConsole(page, "pagespeed_admin", "#/optimizer");
  await ready(page);
  await expect(page.getByTestId("optimizer-absent")).toBeVisible();
  up = true;
  await page.getByRole("button", { name: "Refresh", exact: true }).click();
  await expect(page.getByRole("heading", { level: 2, name: "Health", exact: true })).toBeVisible();
  await expect(page.getByTestId("tile-optimizer-health-value")).toHaveText("Healthy, ready");
  await expect(page.getByTestId("optimizer-absent")).toHaveCount(0);
});

test("the HTML cache report reads as one more section of the page", async ({ page }) => {
  await mockAdmin(page, "pagespeed_admin", F.allReplies());
  await openConsole(page, "pagespeed_admin", "#/optimizer");
  await ready(page);
  const size = (el: Element) => getComputedStyle(el).fontSize;
  await page.getByRole("tab", { name: "Optimizer's cache" }).click();
  const panel = page.locator("#optimizer-html-cache");
  const heading = panel.getByRole("heading", { level: 2 });
  await expect(heading).toBeVisible();
  const sibling = await page.getByRole("heading", { level: 2, name: "Optimizer's cache", exact: true }).evaluate(size);
  expect(await heading.evaluate(size)).toBe(sibling);
  // Its sentences are notes, the size of the page's other notes, not body text.
  const note = await page.getByTestId("serve-savings-source").evaluate(size);
  const sentences = panel.locator("p");
  expect(await sentences.count()).toBeGreaterThan(0);
  for (const p of await sentences.all()) expect(await p.evaluate(size)).toBe(note);
});

test("the HTML cache report keeps the store reasons under the Refused total and lists lookup-counted ones apart", async ({ page }) => {
  const stats = F.STATS_VHOST.body as { variables: Record<string, number> };
  const reportOnly = "Version: 14: on\n\nOptions\n  DaemonHtmlCache (dhc)   report-only\n";
  await mockAdmin(page, "pagespeed_admin", {
    ...F.allReplies(),
    config: { status: 200, body: { config: reportOnly, effective_config: reportOnly } },
    stats_json: {
      status: 200,
      body: {
        ...stats,
        variables: {
          ...stats.variables,
          daemon_html_evaluated: 5_000,
          daemon_html_would_store: 1_200,
          daemon_html_refused: 3_800,
          daemon_html_refused_cookie_request: 4_500,
          daemon_html_refused_no_lifetime: 900,
        },
      },
    },
  });
  await openConsole(page, "pagespeed_admin", "#/optimizer");
  await ready(page);
  // The share keeps its space: "Would store: 1,200 (24%)".
  await expect(page.getByTestId("html-cache-totals")).toContainText("Would store: 1,200 (24%)");
  const store = page.getByTestId("html-cache-reasons");
  await expect(store).toContainText("no_lifetime");
  await expect(store).not.toContainText("cookie_request");
  const lookup = page.getByTestId("html-cache-lookup-reasons");
  await expect(lookup).toContainText("cookie_request");
  await expect(lookup).toContainText("Responses and lookups");
  await expect(page.getByTestId("html-cache-lookup-note")).toContainText("more than the Refused total");
  await expect(page.getByTestId("html-cache-refused-lookup-reasons")).toHaveText("Refused at the store for a reason in the table below: 2,900");
});

test("health answers and statistics do not: each section says what it has", async ({ page }) => {
  await mockAdmin(page, "pagespeed_admin", {
    config: F.CONFIG_VHOST,
    "v1/daemon/health": F.HEALTH_OK,
    "v1/daemon/stats": F.UNSUPPORTED,
  });
  await openConsole(page, "pagespeed_admin", "#/optimizer");
  await ready(page);
  await expect(page.getByTestId("tile-optimizer-health-value")).toHaveText("Healthy, ready");
  await expect(page.getByTestId("statistics-unavailable")).toHaveCount(1);
  await expect(page.getByTestId("statistics-unavailable")).toContainText("this optimizer version does not provide this panel");
  await expect(page.getByTestId("daemon-unreachable")).toHaveCount(0);
  await expect(page.locator("main")).not.toContainText(/HTTP \d{3}|endpoint_unsupported/);
  // The cache tab says the same, in its own words, not an empty tab.
  await page.getByRole("tab", { name: "Optimizer's cache" }).click();
  await expect(page.getByTestId("statistics-unavailable")).toHaveCount(1);
  await expect(page.locator("main")).not.toContainText(/HTTP \d{3}|endpoint_unsupported/);
});

test("health answers and statistics get the optimizer's own 503: a refresh without an answer, not 'unreachable'", async ({ page }) => {
  await mockAdmin(page, "pagespeed_admin", {
    config: F.CONFIG_VHOST,
    "v1/daemon/health": F.HEALTH_OK,
    "v1/daemon/stats": { status: 503, body: { error: "busy" } },
  });
  await openConsole(page, "pagespeed_admin", "#/optimizer");
  await ready(page);
  await expect(page.getByTestId("tile-optimizer-health-value")).toHaveText("Healthy, ready");
  const state = page.getByTestId("statistics-unavailable");
  await expect(state).toContainText("Statistics are not available: the optimizer did not answer this refresh.");
  await expect(state).not.toContainText("unreachable");
});

test("statistics answer and health does not: the health section says so", async ({ page }) => {
  await mockAdmin(page, "pagespeed_admin", { config: F.CONFIG_VHOST, "v1/daemon/stats": F.DAEMON_STATS });
  await openConsole(page, "pagespeed_admin", "#/optimizer");
  await ready(page);
  await expect(page.getByTestId("health-unavailable")).toBeVisible();
  await page.getByRole("tab", { name: "Optimizer's cache" }).click();
  await expect(page.getByText("Cache entries")).toBeVisible();
  await expect(page.getByTestId("daemon-unreachable")).toHaveCount(0);
});

test("phone: the status page does not scroll sideways", async ({ page }) => {
  await page.setViewportSize({ width: 390, height: 844 });
  await mockAdmin(page, "pagespeed_admin", {
    ...F.allReplies(),
    "v1/daemon/cooldowns": F.ok({
      cooldowns: [{ url: `https://www.example.test/${"x".repeat(300)}.png`, reason: "processing", remaining_seconds: 30, duration_seconds: 60 }],
    }),
  });
  await openConsole(page, "pagespeed_admin", "#/optimizer");
  await ready(page);
  expect(
    await page.evaluate(() => document.scrollingElement!.scrollWidth <= document.scrollingElement!.clientWidth + 1),
  ).toBe(true);
});

test("serve-variants: mode, engine counters, the degraded causes as history and the warnings", async ({ page }) => {
  await mockAdmin(page, "pagespeed_admin", {
    ...F.allReplies(),
    config: F.ok({
      config: "Version: 14: on\n\nOptions\n  DaemonHtmlCache (dhc)   serve-variants\n",
      effective_config: "Version: 14: on\n\nOptions\n  DaemonHtmlCache (dhc)   serve-variants\n",
    }),
    stats_json: F.ok({
      variables: {
        daemon_html_evaluated: 10,
        daemon_html_stored: 4,
        daemon_html_serve_unavailable: 3,
        daemon_html_epoch_write_failed: 1,
        daemon_markdown_served: 6,
        daemon_markdown_fallthrough_stale: 2,
        daemon_html_fallthrough_policy_mismatch: 1,
      },
      maxlength: 60,
      timestamp_ms: 1_790_000_000_000,
    }),
  });
  await openConsole(page, "pagespeed_admin", "#/optimizer");
  await ready(page);
  const panel = page.locator("#optimizer-html-cache");
  await expect(page.getByTestId("html-cache-mode")).toContainText("serve-variants");
  await expect(page.getByTestId("html-cache-degraded-history")).toContainText("optimizer library below 1.15");
  await expect(page.getByTestId("html-cache-degraded-history")).toContainText("worker not in a markdown mode");
  await expect(page.getByTestId("html-cache-degraded-history")).toContainText("worker agent-optimize off");
  await expect(page.getByTestId("html-cache-degraded-history")).toContainText("3 requests could not use serving since the web server started");
  await expect(page.getByTestId("html-cache-agent-optimize")).toContainText("AgentOptimize off");
  await expect(page.getByTestId("html-cache-log")).toContainText("LogDir/daemon-html");
  await expect(page.getByTestId("html-cache-warnings")).toContainText("daemon_html_epoch_write_failed");
  await expect(page.getByTestId("html-cache-engine")).toContainText("Markdown answers (200): 6");
  await expect(panel.getByRole("table", { name: /Fall-throughs to the origin page/ })).toContainText("stale");
  await expect(panel.getByRole("table", { name: /Fall-throughs on the stored entry/ })).toContainText("policy_mismatch");
  await expect(page.getByTestId("html-cache-cookie-names")).toContainText("cookie_request");
});

test("serve-cached-html: settings, served by class, shadow sample, reasons and the below-1.15 state", async ({ page }) => {
  const config = [
    "Version: 15: on",
    "",
    "Options",
    "  DaemonHtmlCache (dhc)   serve-cached-html",
    "  DaemonHtmlCacheServeScope (dhcss)   all",
    "  DaemonHtmlCacheMaxAge (dhcma)   600",
    "  DaemonHtmlCacheCredentialed (dhccr)   explicit-public",
    "  DaemonHtmlCacheIgnoreCookies (dhcics)   False",
    "  DaemonHtmlCacheIgnoreCookie (dhcic)   cc_consent trk_*",
    "",
  ].join("\n");
  await mockAdmin(page, "pagespeed_admin", {
    ...F.allReplies(),
    config: F.ok({ config, effective_config: config }),
    stats_json: F.ok({
      variables: {
        daemon_html_evaluated: 10,
        daemon_html_stored: 4,
        daemon_html_served_html: 30,
        daemon_html_served_html_c3: 24,
        daemon_html_served_html_unclassed: 6,
        daemon_html_agent_html_requests: 40,
        daemon_html_shadow_sampled: 200,
        daemon_html_would_serve_html: 50,
        daemon_html_would_serve_body_differs: 1,
        daemon_html_fallthrough_scope: 4,
        daemon_html_invalidated_unsafe: 2,
        daemon_html_fresh_body_changed: 5,
        daemon_html_hit_recorded: 1,
        daemon_html_serve_cached_html_unavailable: 3,
      },
      maxlength: 60,
      timestamp_ms: 1_790_000_000_000,
    }),
  });
  await openConsole(page, "pagespeed_admin", "#/optimizer");
  await ready(page);
  await expect(page.getByTestId("html-cache-mode")).toContainText("serve-cached-html");
  const settings = page.getByTestId("html-cache-settings");
  await expect(settings).toContainText("600 s");
  await expect(settings).toContainText("explicit-public");
  await expect(settings).toContainText("trk_*");
  await expect(settings).toContainText("Built-in ignore list of analytics cookies: off");
  await expect(page.getByTestId("html-cache-served")).toContainText("60%");
  await expect(page.getByTestId("html-cache-shadow")).toContainText("25% of 200 sampled");
  await expect(page.getByTestId("html-cache-variants-only-history")).toContainText("below 1.15");
  await expect(page.getByTestId("html-cache-warnings")).toContainText("daemon_html_hit_recorded");
  await expect(page.locator("#optimizer-html-cache").getByRole("table", { name: /Fall-throughs on the stored entry/ })).toContainText("scope");
});

test("a tripped circuit breaker: what tripped it, when, the mode and generation, and re-arm names that trip", async ({ page }) => {
  const posts: string[] = [];
  let tripped = true;
  const record = (state: string, counter: string, trip_time_s: number, generation: string) => ({
    generation,
    state,
    counter,
    trip_time_s,
  });
  await mockAdmin(page, "pagespeed_admin", {
    ...F.allReplies(),
    config: F.ok({
      config: "Version: 14: on\n\nOptions\n  DaemonHtmlCache (dhc)   serve-variants\n",
      effective_config: "Version: 14: on\n\nOptions\n  DaemonHtmlCache (dhc)   serve-variants\n",
    }),
    // Restarted tripped: nothing evaluated yet, the panel is still "waiting".
    stats_json: F.ok({ variables: {}, maxlength: 60, timestamp_ms: 1_790_000_000_000 }),
    html_cache_breaker: (_n: number, request: MockRequest): Reply => {
      if (request.method === "POST") {
        posts.push(request.url.search);
        tripped = false;
        return F.ok({
          success: true,
          outcome: "rearmed",
          message: "re-armed: cleared daemon_html_hit_forbidden_header (class content) and purged the site's stored pages; generation 4",
          before: record("content", "daemon_html_hit_forbidden_header", 1790000000, "3"),
          before_unreadable: false,
          after: record("armed", "none", 0, "4"),
        });
      }
      return F.ok(
        tripped
          ? {
              available: true,
              persisted: true,
              state: "content",
              mode: "report-only",
              unreadable: false,
              record: record("content", "daemon_html_hit_forbidden_header", 1790000000, "3"),
              write_pending: false,
            }
          : {
              available: true,
              persisted: true,
              state: "armed",
              mode: "serve-variants",
              unreadable: false,
              record: record("armed", "none", 0, "4"),
              write_pending: false,
            },
      );
    },
  });
  await openConsole(page, "pagespeed_admin", "#/optimizer");
  await ready(page);
  await expect(page.getByTestId("html-cache-waiting")).toBeVisible();
  const breaker = page.getByTestId("html-cache-breaker");
  await expect(breaker).toContainText("Circuit breaker: Tripped");
  await expect(breaker).toContainText("daemon_html_hit_forbidden_header");
  await expect(breaker).toContainText("since 2026-09-21 14:13:20 UTC");
  await expect(breaker).toContainText("runs at most report-only (generation 3)");
  await expect(breaker).toContainText("purges this site's stored pages");
  await page.getByTestId("html-cache-breaker-rearm").click();
  await expect(page.getByTestId("html-cache-breaker-rearm-result")).toContainText("re-armed: cleared");
  expect(posts).toEqual(["?rearm=3%3A1790000000"]);
  await expect(breaker).toHaveCount(0);
});

test("a console public by configuration shows the tripped breaker but offers no Re-arm", async ({ page }) => {
  const config = "Version: 14: on\n\nOptions\n  DaemonHtmlCache (dhc)   serve-variants\n  PublicAdminAccess (paa)   True\n";
  const posts: string[] = [];
  await mockAdmin(page, "pagespeed_admin", {
    ...F.allReplies(),
    config: F.ok({ config, effective_config: config }),
    stats_json: F.ok({ variables: {}, maxlength: 60, timestamp_ms: 1_790_000_000_000 }),
    html_cache_breaker: (_n: number, request: MockRequest): Reply => {
      if (request.method === "POST") posts.push(request.url.search);
      return F.ok({
      available: true,
      persisted: true,
      state: "content",
      mode: "report-only",
      unreadable: false,
      record: { generation: "3", state: "content", counter: "daemon_html_hit_forbidden_header", trip_time_s: 1790000000 },
      write_pending: false,
      });
    },
  });
  await openConsole(page, "pagespeed_admin", "#/optimizer");
  await ready(page);
  const breaker = page.getByTestId("html-cache-breaker");
  await expect(breaker).toContainText("Circuit breaker: Tripped");
  const publicLine = page.getByTestId("html-cache-breaker-rearm-public");
  await expect(publicLine).toHaveText(
    "Re-arm from the server itself after the cause is fixed. The documentation gives the steps.",
  );
  await expect(publicLine.getByRole("link", { name: "The documentation" })).toHaveAttribute(
    "href",
    "https://modpagespeed.com/docs/html-cache/#the-breaker",
  );
  await expect(page.getByTestId("html-cache-breaker-rearm")).toHaveCount(0);
  expect(posts).toEqual([]);
});

test("a re-arm the server refuses (403) says why and where the steps are, and changes nothing", async ({ page }) => {
  const config = "Version: 14: on\n\nOptions\n  DaemonHtmlCache (dhc)   serve-variants\n";
  const posts: string[] = [];
  await mockAdmin(page, "pagespeed_admin", {
    ...F.allReplies(),
    config: F.ok({ config, effective_config: config }),
    stats_json: F.ok({ variables: {}, maxlength: 60, timestamp_ms: 1_790_000_000_000 }),
    html_cache_breaker: (_n: number, request: MockRequest): Reply => {
      if (request.method === "POST") {
        posts.push(request.url.search);
        return {
          status: 403,
          body: { error: "Re-arm is accepted from the server itself only while PublicAdminAccess is on." },
        };
      }
      return F.ok({
        available: true,
        persisted: true,
        state: "content",
        mode: "report-only",
        unreadable: false,
        record: { generation: "3", state: "content", counter: "daemon_html_hit_forbidden_header", trip_time_s: 1790000000 },
        write_pending: false,
      });
    },
  });
  await openConsole(page, "pagespeed_admin", "#/optimizer?section=html-cache");
  await ready(page);
  await page.getByTestId("html-cache-breaker-rearm").click();
  const refused = page.getByTestId("breaker-rearm-refused");
  await expect(refused).toHaveText(
    "Re-arm requests are accepted from the server itself only, because this server's admin pages are public " +
      "(PublicAdminAccess on). The documentation gives the steps.",
  );
  await expect(refused.getByRole("link", { name: "The documentation" })).toHaveAttribute(
    "href",
    "https://modpagespeed.com/docs/html-cache/#the-breaker",
  );
  await expect(page.getByTestId("html-cache-breaker-rearm-result")).toHaveCount(0);
  await expect(page.getByTestId("html-cache-breaker")).toContainText("Circuit breaker: Tripped");
  await page.waitForTimeout(1_000);
  expect(posts).toEqual(["?rearm=3%3A1790000000"]);
});

test("a 403 without the module's reason (a proxy, an access rule) is a plain re-arm failure", async ({ page }) => {
  const config = "Version: 14: on\n\nOptions\n  DaemonHtmlCache (dhc)   serve-variants\n";
  const posts: string[] = [];
  await mockAdmin(page, "pagespeed_admin", {
    ...F.allReplies(),
    config: F.ok({ config, effective_config: config }),
    stats_json: F.ok({ variables: {}, maxlength: 60, timestamp_ms: 1_790_000_000_000 }),
    html_cache_breaker: (_n: number, request: MockRequest): Reply => {
      if (request.method === "POST") {
        posts.push(request.url.search);
        return { status: 403, body: { error: "denied by an access rule" } };
      }
      return F.ok({
        available: true,
        persisted: true,
        state: "content",
        mode: "report-only",
        unreadable: false,
        record: { generation: "3", state: "content", counter: "daemon_html_hit_forbidden_header", trip_time_s: 1790000000 },
        write_pending: false,
      });
    },
  });
  await openConsole(page, "pagespeed_admin", "#/optimizer?section=html-cache");
  await ready(page);
  await page.getByTestId("html-cache-breaker-rearm").click();
  await expect(page.getByTestId("html-cache-breaker-rearm-result")).toHaveText(
    "Re-arm failed: HTTP 403: denied by an access rule",
  );
  await expect(page.getByTestId("breaker-rearm-refused")).toHaveCount(0);
});

test("the breaker finding's link brings the HTML cache report into view, with the focus on its heading", async ({ page }) => {
  const config = "Version: 14: on\n\nOptions\n  DaemonHtmlCache (dhc)   serve-variants\n";
  const posts: string[] = [];
  await mockAdmin(page, "pagespeed_admin", {
    ...F.allReplies(),
    config: F.ok({ config, effective_config: config }),
    stats_json: F.ok({ variables: {}, maxlength: 60, timestamp_ms: 1_790_000_000_000 }),
    html_cache_breaker: (_n: number, request: MockRequest): Reply => {
      if (request.method === "POST") {
        posts.push(request.url.search);
        return { status: 403, body: { error: "re-arm refused" } };
      }
      return F.ok({
        available: true,
        persisted: true,
        state: "content",
        mode: "report-only",
        unreadable: false,
        record: { generation: "3", state: "content", counter: "daemon_html_hit_forbidden_header", trip_time_s: 1790000000 },
        write_pending: false,
      });
    },
  });
  await openConsole(page, "pagespeed_admin", "#/optimizer?section=html-cache");
  await ready(page);
  const panel = page.locator("#optimizer-html-cache");
  await expect(panel).toBeVisible();
  await expect(panel).toBeInViewport();
  await expect(page.locator("#optimizer-html-cache-heading")).toBeFocused();
});

test("Work says what the optimizer did, declined and failed at, one table each", async ({ page }) => {
  await mockAdmin(page, "pagespeed_admin", F.allReplies());
  await openConsole(page, "pagespeed_admin", "#/optimizer");
  await ready(page);
  await page.getByRole("tab", { name: "Work", exact: true }).click();
  await expect(page.getByRole("heading", { level: 2, name: "Work", exact: true })).toBeVisible();
  const done = page.getByTestId("work-done");
  await expect(done.getByRole("row", { name: /^Images/ })).toContainText("42");
  await expect(done.getByRole("columnheader")).toHaveText(["Content", "Copies written", "Time spent"]);
  await expect(page.getByTestId("work-formats")).toHaveText("Images written as WebP 20, AVIF 14, JPEG 6, PNG 2.");
  // Time per image job: jobs, average, median, 90th percentile, longest; under 100 jobs the 90th percentile is a dash.
  await expect(page.getByTestId("work-image-jobs-decoded").getByRole("cell")).toHaveText(["31", "587 ms", "420 ms", "—", "2.4 s"]);
  await expect(page.getByTestId("work-image-jobs-skipped").getByRole("rowheader")).toHaveText(
    "Jobs that ended before decoding (for example already done, unsupported type, or unreadable source)",
  );
  await expect(page.getByTestId("work-declined").getByRole("row", { name: /purged meanwhile/ })).toContainText("3");
  await expect(page.getByTestId("work-trouble").getByRole("row", { name: /failed after every retry/ })).toContainText("10");
  await expect(page.getByTestId("work-trouble").getByRole("row", { name: /page work the module may not ask for/ })).toContainText("5");
  // No finding is raised from these counters.
  await expect(page.locator("main")).not.toContainText("could not read from its cache");
});

test("URLs on hold link to the URL's page and name the reason in words", async ({ page }) => {
  await mockAdmin(page, "pagespeed_admin", {
    ...F.allReplies(),
    "v1/daemon/cooldowns": {
      status: 200,
      body: {
        cooldowns: [
          { url: "/a.css", hostname: "www.example.test", scheme: "https", reason: "write_failure", remaining_seconds: 42, duration_seconds: 60 },
          { url: "not a path", reason: "mystery", remaining_seconds: 5 },
        ],
      },
    },
  });
  await openConsole(page, "pagespeed_admin", "#/optimizer?section=cache");
  await ready(page);
  const frame = page.getByRole("region", { name: "URLs on hold" });
  await expect(frame.getByRole("columnheader")).toHaveText(["URL", "Reason", "Tried again in", "Hold time"]);
  const link = frame.getByRole("link", { name: "https://www.example.test/a.css" });
  await expect(link).toHaveAttribute("href", "#/urls/detail?url=%2Fa.css&host=www.example.test&scheme=https");
  await expect(frame.getByRole("row", { name: /a\.css/ })).toContainText("Write failed");
  // An entry the console cannot key stays text, and an unknown reason is not shown as a code.
  const odd = frame.getByRole("row", { name: /not a path/ });
  await expect(odd.getByRole("link")).toHaveCount(0);
  await expect(odd).not.toContainText("mystery");
});

test("health rows: the browser sandbox and the system call filter, worded as states", async ({ page }) => {
  await mockAdmin(page, "pagespeed_admin", {
    ...F.allReplies(),
    "v1/daemon/health": { status: 200, body: { ...(F.HEALTH_OK.body as Record<string, unknown>), browser_sandbox: "on", syscall_filter: "filtered" } },
  });
  await openConsole(page, "pagespeed_admin", "#/optimizer");
  await ready(page);
  await expect(page.getByTestId("browser-sandbox-state").locator("td")).toHaveText("on");
  await expect(page.getByTestId("syscall-filter-state").locator("td")).toHaveText("on");
});

test("the chosen tab is in the address, so a reload opens it again", async ({ page }) => {
  await mockAdmin(page, "pagespeed_admin", F.allReplies());
  await openConsole(page, "pagespeed_admin", "#/optimizer");
  await ready(page);
  await page.getByRole("tab", { name: "Optimizer's cache" }).click();
  await expect(page).toHaveURL(/#\/optimizer\?section=cache$/);
  await page.getByRole("tab", { name: "Work", exact: true }).click();
  await expect(page).toHaveURL(/#\/optimizer\?section=work$/);
  await page.reload();
  await ready(page);
  await expect(page.getByRole("tab", { name: "Work", exact: true })).toHaveAttribute("aria-selected", "true");
  // Status is the page's default: no section= for it, and no history entry for a tab.
  await page.getByRole("tab", { name: "Status", exact: true }).click();
  await expect(page).toHaveURL(/#\/optimizer$/);
});

test("a section link followed on the page itself selects its tab and moves focus to its heading", async ({ page }) => {
  await mockAdmin(page, "pagespeed_admin", F.allReplies());
  await openConsole(page, "pagespeed_admin", "#/optimizer");
  await ready(page);
  await expect(page.getByRole("tab", { name: "Status", exact: true })).toHaveAttribute("aria-selected", "true");
  await page.evaluate(() => {
    location.hash = "#/optimizer?section=cache";
  });
  await expect(page.getByRole("tab", { name: "Optimizer's cache" })).toHaveAttribute("aria-selected", "true");
  await expect(page.getByRole("heading", { level: 2, name: "Optimizer's cache", exact: true })).toBeFocused();
});

test("the tabs work from the keyboard: arrows, Home and End move the selection, Tab enters the panel", async ({ page }) => {
  await mockAdmin(page, "pagespeed_admin", F.allReplies());
  await openConsole(page, "pagespeed_admin", "#/optimizer");
  await ready(page);
  const tab = (name: string) => page.getByRole("tab", { name, exact: true });
  await tab("Status").focus();
  await page.keyboard.press("ArrowRight");
  await expect(tab("Optimizer's cache")).toBeFocused();
  await expect(tab("Optimizer's cache")).toHaveAttribute("aria-selected", "true");
  await page.keyboard.press("End");
  await expect(tab("Work")).toBeFocused();
  await expect(tab("Work")).toHaveAttribute("aria-selected", "true");
  await page.keyboard.press("ArrowRight");
  await expect(tab("Status")).toBeFocused();
  await page.keyboard.press("End");
  await page.keyboard.press("Home");
  await expect(tab("Status")).toHaveAttribute("aria-selected", "true");
  // One tab stop: Tab leaves the tab list for the panel.
  await page.keyboard.press("Tab");
  await expect(page.getByRole("tabpanel")).toBeFocused();
});

test("three plain tiles lead Status, and every figure counted over time states the optimizer's window", async ({ page }) => {
  const health = F.HEALTH_OK.body as Record<string, unknown>;
  const checks = { ...(health.checks as Record<string, unknown>), shared_config_version: { pass: true } };
  await mockAdmin(page, "pagespeed_admin", { ...F.allReplies(), "v1/daemon/health": { status: 200, body: { ...health, checks } } });
  await openConsole(page, "pagespeed_admin", "#/optimizer");
  await ready(page);
  const tiles = page.getByTestId("optimizer-tiles");
  await expect(tiles.locator(".stat-tile-label")).toHaveText(["Optimizer health", "Settings format", "Work queued or running"]);
  await expect(page.getByTestId("tile-settings-format-value")).toHaveText("No difference seen");
  // Nothing else on the page holds their detail: no tile is a link.
  await expect(tiles.getByRole("link")).toHaveCount(0);
  await expect(page.getByRole("row", { name: /Module and optimizer use the same settings format/ })).toContainText("Pass");
  for (const tab of ["Status", "Optimizer's cache", "Work"]) {
    await page.getByRole("tab", { name: tab, exact: true }).click();
    const windows = await page.locator("main [data-window]").evaluateAll((els) =>
      els.map((el) => [el.getAttribute("data-window"), el.getAttribute("data-source")]),
    );
    for (const [window, source] of windows) {
      expect(window).toMatch(/^since the optimizer /);
      expect(source).toBe("optimizer");
    }
    if (tab !== "Status") expect(windows.length).toBeGreaterThan(0);
  }
});

test("a settings format the module does not share says so, with the optimizer's own advice", async ({ page }) => {
  const health = F.HEALTH_OK.body as Record<string, unknown>;
  const detail = "Settings format differs from a component sharing this cache directory. Align the versions of the components sharing this cache directory.";
  const checks = { ...(health.checks as Record<string, unknown>), shared_config_version: { pass: false, detail } };
  await mockAdmin(page, "pagespeed_admin", { ...F.allReplies(), "v1/daemon/health": { status: 200, body: { ...health, checks } } });
  await openConsole(page, "pagespeed_admin", "#/optimizer");
  await ready(page);
  const tile = page.getByTestId("tile-settings-format");
  await expect(tile.locator(".stat-tile-value")).toHaveText("Not the module's");
  await expect(tile).toContainText("Align the versions");
  // The value says it failed; the optimizer's words follow without a second "Fail".
  await expect(tile.locator(".stat-tile-context")).toHaveText(detail);
  await expect(page.getByRole("row", { name: /same settings format/ })).toContainText(`Fail: ${detail}`);
});

test("an optimizer without the settings-format check has no tile for it", async ({ page }) => {
  await mockAdmin(page, "pagespeed_admin", F.allReplies());
  await openConsole(page, "pagespeed_admin", "#/optimizer");
  await ready(page);
  await expect(page.getByTestId("optimizer-tiles").locator(".stat-tile-label")).toHaveText(["Optimizer health", "Work queued or running"]);
});

test("a busy optimizer says so, and a field it does not report hides its row", async ({ page }) => {
  const health = F.HEALTH_OK.body as Record<string, unknown>;
  const all = F.allReplies();
  const stats = { ...((all["v1/daemon/stats"] as { body: Record<string, unknown> }).body) };
  delete stats.subresource_refusals;
  await mockAdmin(page, "pagespeed_admin", {
    ...all,
    "v1/daemon/health": { status: 200, body: { ...health, ready: false } },
    "v1/daemon/stats": { status: 200, body: stats },
  });
  await openConsole(page, "pagespeed_admin", "#/optimizer");
  await ready(page);
  await expect(page.getByTestId("tile-optimizer-health-value")).toHaveText("Healthy, every worker thread busy");
  await page.getByRole("tab", { name: "Work", exact: true }).click();
  const declined = page.getByTestId("work-declined");
  await expect(declined.getByRole("row", { name: /purged meanwhile/ })).toBeVisible();
  await expect(declined.getByRole("row", { name: /Fetched answers not shared/ })).toHaveCount(0);
});

test("a failing optimizer's health tile is marked as an error and announced", async ({ page }) => {
  const health = F.HEALTH_OK.body as Record<string, unknown>;
  await mockAdmin(page, "pagespeed_admin", { ...F.allReplies(), "v1/daemon/health": { status: 200, body: { ...health, status: "degraded" } } });
  await openConsole(page, "pagespeed_admin", "#/optimizer");
  await ready(page);
  const value = page.getByTestId("tile-optimizer-health-value");
  await expect(value).toHaveText("Failing");
  await expect(value).toHaveAttribute("role", "status");
  await expect(value.locator(".status-dot-error")).toHaveCount(1);
});

test("with a split under partial coverage, the savings card says the whole total and the split of the bytes it covers", async ({ page }) => {
  const stats = F.DAEMON_STATS.body as Record<string, unknown>;
  const split = (original: number, compressed: number, optimized: number) => ({
    original_bytes: original,
    compressed_original_bytes: compressed,
    optimized_bytes: optimized,
  });
  const serve_savings = {
    // 9,500,000 of the CSS bytes carry the split; images carry none.
    css: { hits: 40, original_bytes: 10_000_000, optimized_bytes: 2_000_000, split: split(9_500_000, 2_200_000, 1_900_000) },
    image: { hits: 10, original_bytes: 900_000, optimized_bytes: 260_000 },
  };
  await mockAdmin(page, "pagespeed_admin", { ...F.allReplies(), "v1/daemon/stats": F.ok({ ...stats, serve_savings }) });
  await openConsole(page, "pagespeed_admin", "#/optimizer?section=cache");
  await ready(page);
  const card = page.getByTestId("serve-savings-card");
  await expect(card.getByTestId("serve-savings-total")).toHaveText(
    "Saved 8.24 MB of 10.4 MB in total. Of the 9.06 MB with a known split, 293 KB by optimization, 6.96 MB by compression; the rows below cover those bytes.",
  );
  await expect(card.getByTestId("serve-savings-coverage")).toHaveText("Split known for 87% of these bytes.");
  await expect(card).toContainText("Bars are not on one scale");
});

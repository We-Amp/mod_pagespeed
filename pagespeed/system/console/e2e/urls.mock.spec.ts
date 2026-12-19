// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.

// The URLs page: every state, mocked end to end. Data states run on the
// whole-server console (pagespeed_global_admin + CONFIG_GLOBAL); the
// per-vhost console is the allReplies() default (the three cache leaves
// answer 403 there).
// Self-contained (support/mock-admin.ts); run after build.sh.

import { expect, test, type Page } from "@playwright/test";
import * as F from "./support/fixtures";
import { mockAdmin, openConsole, ORIGIN, type Reply, type Responder } from "./support/mock-admin";

test.use({ locale: "en-US", timezoneId: "UTC" });

async function ready(page: Page) {
  await expect(page.getByRole("heading", { level: 1, name: "URLs" })).toBeVisible();
  await expect(page.locator("main .loading")).toHaveCount(0);
}

const globalReplies = (urls: Parameters<typeof mockAdmin>[2]["v1/daemon/cache/urls"]) => ({
  ...F.allReplies(),
  config: F.CONFIG_GLOBAL,
  "v1/daemon/cache/urls": urls,
});

test("lists the first page and pages to the second", async ({ page }) => {
  await mockAdmin(page, "pagespeed_global_admin", globalReplies(F.URLS_TWO_PAGES));
  await openConsole(page, "pagespeed_global_admin", "#/urls");
  await ready(page);
  await expect(page.getByText("https://www.example.test/", { exact: true })).toBeVisible();
  await expect(page.getByText("https://www.example.test/hero.png")).toBeVisible();
  await expect(page.getByTestId("urls-pager")).toContainText("1–2 of 3");
  await expect(page.getByTestId("urls-prev")).toBeDisabled();
  await page.getByTestId("urls-next").click();
  await expect(page.getByText("http://cdn.example.test/app.js?v=2")).toBeVisible();
  await expect(page.getByTestId("urls-pager")).toContainText("3–3 of 3");
  await expect(page.getByTestId("urls-next")).toBeDisabled();
  await page.getByTestId("urls-prev").click();
  await expect(page.getByText("https://www.example.test/hero.png")).toBeVisible();
});

test("per-vhost console explains the scope and links to the whole-server console", async ({ page }) => {
  await mockAdmin(page, "pagespeed_admin", F.allReplies());
  await openConsole(page, "pagespeed_admin", "#/urls");
  await ready(page);
  await expect(page.getByTestId("urls-per-vhost")).toBeVisible();
  await expect(
    page.getByRole("link", { name: "whole-server console", exact: true }),
  ).toHaveAttribute("href", "/pagespeed_global_admin/#/urls");
  // The nav entry is hidden on a per-vhost console.
  await expect(page.locator(".nav-item")).toHaveCount(12);
  await expect(page.getByRole("link", { name: "URLs", exact: true })).toHaveCount(0);
});

test("a per-vhost console stops asking the cache/urls leaf after its one whole_server_console_only 403", async ({ page }) => {
  const mock = await mockAdmin(page, "pagespeed_admin", F.allReplies());
  await openConsole(page, "pagespeed_admin", "#/urls");
  await ready(page);
  await expect(page.getByTestId("urls-per-vhost")).toBeVisible();
  // The poll interval is 10 s; without the fix a longer wait would still
  // keep asking every interval forever. One request is the worst case.
  await page.waitForTimeout(7000);
  expect(mock.calls("v1/daemon/cache/urls")).toBeLessThanOrEqual(1);
});

test("a console that already knows it is per-vhost never asks the cache/urls leaf", async ({ page }) => {
  const mock = await mockAdmin(page, "pagespeed_admin", F.allReplies());
  // Land on Overview first and let /config settle the scope before this
  // page ever mounts -- the console's own scope state then already says
  // "per-vhost" before the cache/urls leaf would be asked for the first time.
  await openConsole(page, "pagespeed_admin", "#/overview");
  await expect.poll(() => mock.calls("config")).toBeGreaterThan(0);
  await page.evaluate(() => {
    location.hash = "#/urls";
  });
  await ready(page);
  await expect(page.getByTestId("urls-per-vhost")).toBeVisible();
  await page.waitForTimeout(7000);
  expect(mock.calls("v1/daemon/cache/urls")).toBe(0);
});

test("a module without the cache leaves explains instead of erroring", async ({ page }) => {
  await mockAdmin(page, "pagespeed_global_admin", {
    ...globalReplies(undefined),
  });
  await openConsole(page, "pagespeed_global_admin", "#/urls");
  await ready(page);
  await expect(page.getByTestId("urls-no-support")).toBeVisible();
  await expect(page.getByTestId("urls-no-support")).toContainText(
    "This module version cannot show",
  );
});

test("an optimizer below the floor is named with the minimum version", async ({ page }) => {
  await mockAdmin(page, "pagespeed_global_admin", {
    ...globalReplies(F.UNSUPPORTED),
    "v1/daemon/health": F.HEALTH_BELOW_FLOOR,
  });
  await openConsole(page, "pagespeed_global_admin", "#/urls");
  await ready(page);
  await expect(page.getByTestId("urls-no-support")).toContainText("2.0.41");
  await expect(page.getByTestId("urls-no-support")).toContainText("2.0.3");
});

test("an unreachable daemon renders the shared empty state", async ({ page }) => {
  await mockAdmin(page, "pagespeed_global_admin", globalReplies(F.UNREACHABLE));
  await openConsole(page, "pagespeed_global_admin", "#/urls");
  await ready(page);
  const state = page.getByTestId("urls-unreachable");
  await expect(state.locator(".empty-title")).toHaveText("Optimizer not answering");
  await expect(state).toContainText("The optimizer is configured but not answering.");
  // The transport's words stay out of the page.
  await expect(state).not.toContainText(/HTTP \d{3}|daemon_|unreachable/);
});

test("an optimizer that answers 503 itself is not called unreachable", async ({ page }) => {
  await mockAdmin(page, "pagespeed_global_admin", globalReplies({ status: 503, body: { error: "busy" } }));
  await openConsole(page, "pagespeed_global_admin", "#/urls");
  await ready(page);
  const state = page.getByTestId("urls-unreachable");
  await expect(state.locator(".empty-title")).toHaveText("Optimizer did not answer");
  await expect(state).toContainText("The optimizer did not answer this refresh; the next refresh tries again.");
  await expect(state).not.toContainText(/unreachable/i);
});

test("an empty index says so", async ({ page }) => {
  await mockAdmin(page, "pagespeed_global_admin", globalReplies(F.URLS_EMPTY));
  await openConsole(page, "pagespeed_global_admin", "#/urls");
  await ready(page);
  await expect(page.getByTestId("urls-empty")).toContainText("No URLs recorded yet");
});

test("a garbage reply shows no NaN and no broken pager", async ({ page }) => {
  await mockAdmin(page, "pagespeed_global_admin", globalReplies(F.URLS_MALFORMED));
  await openConsole(page, "pagespeed_global_admin", "#/urls");
  await ready(page);
  await expect(page.getByText("https://ok.test/ok.png")).toBeVisible();
  await expect(page.getByTestId("urls-pager")).toContainText("1–1");
  await expect(page.getByTestId("urls-pager")).not.toContainText("of -");
  await expect(page.getByTestId("urls-pager")).not.toContainText("NaN");
  await expect(page.getByTestId("urls-next")).toBeDisabled(); // has_more "yes" is not true
});

test("duplicate index entries render as separate rows", async ({ page }) => {
  const dup = { url: "/dup.png", hostname: "a.test", scheme: "https", alternate_count: 1 };
  await mockAdmin(page, "pagespeed_global_admin", {
    ...F.allReplies(),
    config: F.CONFIG_GLOBAL,
    "v1/daemon/cache/urls": {
      status: 200,
      body: { urls: [dup, dup], offset: 0, limit: 50, next_offset: 2, has_more: false, total: 2 },
    },
  });
  await openConsole(page, "pagespeed_global_admin", "#/urls");
  await ready(page);
  // The daemon sent the same entry twice: both rows render (distinct each keys).
  await expect(page.getByTestId("urls-table").locator("tbody tr")).toHaveCount(2);
  await expect(page.getByRole("link", { name: "https://a.test/dup.png" })).toHaveCount(2);
  await expect(page.getByTestId("urls-pager")).toContainText("1–2 of 2");
});

test("a busy (429) refresh keeps the table and the pager", async ({ page }) => {
  let busy = false;
  await mockAdmin(page, "pagespeed_global_admin", {
    ...F.allReplies(),
    config: F.CONFIG_GLOBAL,
    "v1/daemon/cache/urls": (call, request) =>
      busy
        ? F.BUSY
        : typeof F.URLS_TWO_PAGES === "function"
          ? F.URLS_TWO_PAGES(call, request)
          : F.URLS_TWO_PAGES,
  });
  await openConsole(page, "pagespeed_global_admin", "#/urls");
  await ready(page);
  await expect(page.getByTestId("urls-table")).toBeVisible();
  await expect(page.getByTestId("urls-pager")).toContainText("1–2 of 3");
  // Another tab holds the daemon's one in-flight read: this page's refresh
  // gets a 429. The poller's busy rule keeps the last view; no error branch.
  busy = true;
  await Promise.all([
    page.waitForResponse((r) => r.url().includes("/v1/daemon/cache/urls") && r.status() === 429),
    page.getByRole("button", { name: "Refresh", exact: true }).click(),
  ]);
  await page.waitForTimeout(150); // let the page process the answer
  await expect(page.getByTestId("urls-table")).toBeVisible();
  await expect(page.getByText("https://www.example.test/hero.png")).toBeVisible();
  await expect(page.getByTestId("urls-pager")).toContainText("1–2 of 3");
  await expect(page.locator("main [role='alert']")).toHaveCount(0);
  await expect(page.getByTestId("refresh-notice")).toHaveCount(0);
  // A busy answer is not a failure: the next refresh recovers on its own.
  busy = false;
  await page.getByRole("button", { name: "Refresh", exact: true }).click();
  await expect(page.getByTestId("urls-table")).toBeVisible();
  await expect(page.getByTestId("urls-pager")).toContainText("1–2 of 3");
});

test("filter and sort cover the current page, and say so", async ({ page }) => {
  await mockAdmin(page, "pagespeed_global_admin", globalReplies(F.URLS_TWO_PAGES));
  await openConsole(page, "pagespeed_global_admin", "#/urls");
  await ready(page);
  await expect(page.getByTestId("urls-filter-note")).toHaveText("Filter and sort apply to the 2 URLs on this page.");
  await expect(page.getByTestId("urls-search")).toHaveAttribute("placeholder", "Filter URLs on this page");
  await page.getByTestId("urls-search").fill("hero");
  await expect(page.getByTestId("urls-table")).toContainText("hero.png");
  // Page 1 holds "/" and "/hero.png" of www.example.test: one row matches.
  await expect(page.getByTestId("urls-table").locator("tbody tr")).toHaveCount(1);
  await expect(page.getByTestId("urls-count")).toHaveText("1 of 2");
  // Nothing on this page matches: the line points to the lookup below.
  await page.getByTestId("urls-search").fill("nothing-like-this");
  await expect(page.getByTestId("urls-no-match")).toHaveText(
    "No match on this page of 3. Paste the full URL in Look up any URL below.",
  );
  await expect(page.getByRole("heading", { level: 2, name: "Look up any URL" })).toBeVisible();
  await page.getByTestId("urls-search").fill("");
  // Sort by variants descending: the 3-variant row first.
  await page.getByRole("button", { name: "Stored entries" }).click();
  const firstRow = page.getByTestId("urls-table").locator("tbody tr").first();
  await expect(firstRow).toContainText("https://www.example.test/");
});

test("a row that is not in cooldown says so instead of showing nothing", async ({ page }) => {
  await mockAdmin(page, "pagespeed_global_admin", {
    ...globalReplies(F.URLS_TWO_PAGES),
    "v1/daemon/cooldowns": {
      status: 200,
      body: { cooldowns: [{ url: "/hero.png", hostname: "www.example.test", scheme: "https", reason: "processing", remaining_seconds: 42 }] },
    },
  });
  await openConsole(page, "pagespeed_global_admin", "#/urls");
  await ready(page);
  const firstRow = page.getByTestId("urls-table").locator("tbody tr", { hasText: "www.example.test/hero.png" }).first();
  await expect(firstRow.locator("[data-label='On hold']")).not.toHaveText("—");
  const otherRow = page.getByTestId("urls-table").locator("tbody tr", { hasNotText: "hero.png" }).first();
  await expect(otherRow.locator("[data-label='On hold']")).toHaveText("—");
});

test("a row opens the entry's detail view, carrying its site to the lookups", async ({ page }) => {
  // The optimizer stores entries per site: a lookup without the list entry's
  // site is "not in index". Answer only when the request carries it.
  const sites: Array<string | null> = [];
  const needsSite =
    (reply: Reply): Responder =>
    (_call, request) => {
      const site = request.url.searchParams.get("site");
      sites.push(site);
      return site === F.HERO_SITE ? reply : { status: 404, body: { error: "no_record_returned" } };
    };
  await mockAdmin(page, "pagespeed_global_admin", {
    ...globalReplies(F.URLS_TWO_PAGES),
    "v1/daemon/cache/alternates": needsSite(F.ALTERNATES_HERO),
    "v1/daemon/cache/content": needsSite(F.CONTENT_HERO),
  });
  await openConsole(page, "pagespeed_global_admin", "#/urls");
  await ready(page);
  await page.getByRole("link", { name: "https://www.example.test/hero.png" }).click();
  // The row's link carries its site, and marks the address as the index's own row.
  expect(page.url()).toContain(`#/urls/detail?url=%2Fhero.png&host=www.example.test&scheme=https&site=${F.HERO_SITE}&from=index`);
  await expect(page.getByTestId("url-detail-url")).toHaveText("https://www.example.test/hero.png");
  await expect(page.getByTestId("variants-table")).toBeVisible();
  expect(sites.length).toBeGreaterThan(0);
  expect(sites.every((s) => s === F.HERO_SITE)).toBe(true);
});

// The list shows one page of the index; a URL the operator already has goes
// straight to its page.
test("Inspect a URL opens the URL's page, whether or not it is on this page of the index", async ({ page }) => {
  await mockAdmin(page, "pagespeed_global_admin", {
    ...globalReplies(F.URLS_TWO_PAGES),
    cache: F.cacheWithLookup(),
    "v1/daemon/cache/alternates": F.ALTERNATES_NOT_IN_INDEX,
  });
  await openConsole(page, "pagespeed_global_admin", "#/urls");
  await ready(page);
  // The filter stays the page's search box; the inspect input is its own, labelled control.
  await expect(page.getByTestId("urls-search")).toBeVisible();
  const input = page.getByRole("searchbox", { name: "Inspect a URL" });
  await input.fill("https://www.example.test/never-listed.jpg");
  await input.press("Enter");
  await expect(page.getByTestId("url-detail-url")).toHaveText("https://www.example.test/never-listed.jpg");
  await expect(page.getByTestId("url-verdict")).toHaveText(/^No record\. /);
  await expect(page.getByTestId("url-holds-stored-page")).toContainText("Not found.");
});

test("per-vhost console: the index is not shown, and a URL can still be inspected", async ({ page }) => {
  await mockAdmin(page, "pagespeed_admin", { ...F.allReplies(), cache: F.cacheWithLookup() });
  await openConsole(page, "pagespeed_admin", "#/urls");
  await ready(page);
  await expect(page.getByTestId("urls-per-vhost")).toBeVisible();
  await page.getByTestId("inspect-url").fill("https://www.example.test/a.css");
  await page.getByTestId("inspect-url").press("Enter");
  await expect(page.getByTestId("url-cache-holds")).toBeVisible();
});

test("the way back from a URL's page returns to the same page of the list and filter", async ({ page }) => {
  await mockAdmin(page, "pagespeed_global_admin", {
    ...globalReplies(F.URLS_TWO_PAGES),
    "v1/daemon/cache/alternates": F.ALTERNATES_NOT_IN_INDEX,
  });
  await openConsole(page, "pagespeed_global_admin", "#/urls");
  await ready(page);
  await page.getByTestId("urls-next").click();
  await expect(page.getByTestId("urls-pager")).toContainText("3–3 of 3");
  await page.getByTestId("urls-search").fill("app");
  // The view is in the address, written in place.
  await expect.poll(() => page.evaluate(() => window.location.hash)).toBe("#/urls?offset=2&q=app");
  await page.getByRole("link", { name: "http://cdn.example.test/app.js?v=2" }).click();
  await expect(page.getByRole("heading", { level: 1, name: "http://cdn.example.test/app.js?v=2" })).toBeVisible();
  await page.getByRole("link", { name: "Back to URLs" }).click();
  await ready(page);
  await expect(page.getByTestId("urls-search")).toHaveValue("app");
  await expect(page.getByTestId("urls-pager")).toContainText("3–3 of 3");
  await expect(page.getByTestId("urls-table").locator("tbody tr")).toHaveCount(1);
});

test("the URL list starts with the hosts the optimizer served most", async ({ page }) => {
  const daemon = F.OPT_STATS_PAGE.body as Record<string, unknown>;
  await mockAdmin(page, "pagespeed_global_admin", {
    ...F.allReplies(),
    config: F.CONFIG_GLOBAL,
    "v1/daemon/stats": {
      status: 200,
      body: { ...daemon, serve_savings_by_host: { hosts: [{ host: "www.example.test", hits: 280, original_bytes: 10, optimized_bytes: 5 }, { host: "lab.example.test", hits: 2, original_bytes: 10, optimized_bytes: 5 }], limit: 32, other: { hits: 0, original_bytes: 0, optimized_bytes: 0 } } },
    },
    "v1/daemon/cache/urls": {
      status: 200,
      body: {
        has_more: false, limit: 50, offset: 0, total: 3,
        urls: [
          { url: "/a-fixture", hostname: "lab.example.test", scheme: "https", alternate_count: 3, site: "x" },
          { url: "/b-fixture", hostname: "lab.example.test", scheme: "https", alternate_count: 3, site: "x" },
          { url: "/z-page", hostname: "www.example.test", scheme: "https", alternate_count: 1, site: "y" },
        ],
      },
    },
  });
  await openConsole(page, "pagespeed_global_admin", "#/urls");
  const first = page.getByTestId("urls-table").locator("tbody tr").first();
  await expect(first).toContainText("https://www.example.test/z-page");
  await expect(page.getByTestId("urls-order")).toHaveText("Sorted by host (busiest first), then URL.");
  await expect(page.getByTestId("urls-order-default")).toHaveCount(0);
  // Another order, then back to the default one.
  await page.getByRole("button", { name: "URL", exact: true }).click();
  await expect(page.getByTestId("urls-order")).toContainText("Sorted by URL, ascending.");
  await expect(page.getByTestId("urls-order-default")).toHaveText("Reset sort");
  await expect(first).toContainText("https://lab.example.test/a-fixture");
  await page.getByTestId("urls-order-default").click();
  await expect(page.getByTestId("urls-order")).toContainText("Sorted by host (busiest first)");
  await expect(first).toContainText("https://www.example.test/z-page");
});

test("a per-vhost console whose whole-server console refuses visitors shows no link to it, and no filter for a list it cannot show", async ({ page }) => {
  await mockAdmin(page, "pagespeed_admin", F.allReplies());
  // The server keeps the whole-server console closed: every path under it is a 403.
  await page.route(`${ORIGIN}/pagespeed_global_admin/**`, (route) => route.fulfill({ status: 403, contentType: "text/html", body: "Forbidden" }));
  await openConsole(page, "pagespeed_admin", "#/urls");
  await ready(page);
  await expect(page.getByTestId("urls-per-vhost")).toBeVisible();
  await expect(page.getByRole("link", { name: "whole-server console", exact: true })).toHaveCount(0);
  await expect(page.getByTestId("urls-search")).toHaveCount(0);
  // Inspecting one URL still works on a per-host console.
  await expect(page.getByRole("button", { name: "Inspect" })).toBeVisible();
});

test("the list says what it is, pages above and below, and leaves out columns that say nothing", async ({ page }) => {
  await mockAdmin(page, "pagespeed_global_admin", {
    ...globalReplies(F.URLS_TWO_PAGES),
    "v1/daemon/cooldowns": { status: 200, body: { cooldowns: [] } },
  });
  await openConsole(page, "pagespeed_global_admin", "#/urls");
  await ready(page);
  await expect(page.locator(".page-subtitle")).toHaveText("URLs the optimizer has seen since it started.");
  await expect(page.getByTestId("urls-purge-note")).toHaveText("A purged URL can stay in the console's URL list for a while after the purge.");
  // One pager above the table and one below, in step.
  await expect(page.getByTestId("urls-pager-top")).toContainText("1–2 of 3");
  await page.getByTestId("urls-next-top").click();
  await expect(page.getByTestId("urls-pager")).toContainText("3–3 of 3");
  await expect(page.getByTestId("urls-pager-top")).toContainText("3–3 of 3");
  // What a stored entry is, on its header.
  await expect(page.getByRole("columnheader", { name: "Stored entries" })).toHaveAttribute(
    "title",
    "Optimized variants plus the original and bookkeeping records.",
  );
  // No row is on hold: no On hold column.
  await expect(page.getByRole("columnheader", { name: "On hold" })).toHaveCount(0);
  await expect(page.getByRole("columnheader", { name: "Host" })).toHaveCount(1);
  // The path reads first; the scheme and host are the link's secondary part.
  const link = page.getByRole("link", { name: "http://cdn.example.test/app.js?v=2" });
  await expect(link.locator(".url-origin")).toHaveText("http://cdn.example.test");
});

test("under a host filter the Host column is left out", async ({ page }) => {
  await mockAdmin(page, "pagespeed_global_admin", globalReplies(F.URLS_TWO_PAGES));
  await openConsole(page, "pagespeed_global_admin", "#/urls?lens=www.example.test");
  await ready(page);
  await expect(page.getByTestId("urls-lens")).toBeVisible();
  await expect(page.getByTestId("urls-table")).toBeVisible();
  await expect(page.getByRole("columnheader", { name: "Host" })).toHaveCount(0);
});

test("under a host filter the counts are of that host's rows, and a page without any says so", async ({ page }) => {
  // The answer here is not narrowed to the host: page 1 holds two rows of www.example.test only.
  await mockAdmin(page, "pagespeed_global_admin", globalReplies(F.URLS_TWO_PAGES));
  await openConsole(page, "pagespeed_global_admin", "#/urls?lens=cdn.example.test");
  await ready(page);
  await expect(page.getByTestId("urls-none-shown")).toContainText("No URLs of cdn.example.test on this page of the index");
  await expect(page.getByTestId("urls-table")).toHaveCount(0);
  await expect(page.getByTestId("urls-filter-note")).toHaveCount(0);
  await expect(page.getByTestId("urls-no-match")).toHaveCount(0);
  await expect(page.getByText("0–0")).toHaveCount(0);
  // The next page of the index is still reachable, and holds the host's row.
  await page.getByTestId("urls-next").click();
  await expect(page.getByTestId("urls-filter-note")).toHaveText("Filter and sort apply to the 1 URL on this page.");
  await expect(page.getByTestId("urls-table").locator("tbody tr")).toHaveCount(1);
});

test("under a host filter an answer that was not narrowed to the host gives no range or total", async ({ page }) => {
  // The optimizer ignored hostname=: the page holds two hosts' rows, and the total counts every host.
  await mockAdmin(page, "pagespeed_global_admin", globalReplies(F.ok({
    urls: [
      { url: "/", hostname: "www.example.test", scheme: "https", alternate_count: 3, cache_key: "https://www.example.test/" },
      { url: "/app.js", hostname: "cdn.example.test", scheme: "https", alternate_count: 1, cache_key: "https://cdn.example.test/app.js" },
    ],
    offset: 0, limit: 50, next_offset: 2, has_more: true, total: 56,
  })));
  await openConsole(page, "pagespeed_global_admin", "#/urls?lens=cdn.example.test");
  await ready(page);
  const pagerWindow = page.getByTestId("urls-pager").locator(".pager-window");
  await expect(pagerWindow).toHaveText("1 URL of cdn.example.test on this page");
  await expect(pagerWindow).not.toContainText("56");
});

test("under a host filter the pager gives no total, even when every row on the page is the host's", async ({ page }) => {
  // The answer does not say whether it was narrowed: its total may count every host.
  await mockAdmin(page, "pagespeed_global_admin", globalReplies(F.ok({
    urls: [
      { url: "/a.js", hostname: "cdn.example.test", scheme: "https", alternate_count: 1, cache_key: "https://cdn.example.test/a.js" },
      { url: "/b.js", hostname: "cdn.example.test", scheme: "https", alternate_count: 1, cache_key: "https://cdn.example.test/b.js" },
    ],
    offset: 0, limit: 50, next_offset: 2, has_more: true, total: 400,
  })));
  await openConsole(page, "pagespeed_global_admin", "#/urls?lens=cdn.example.test");
  await ready(page);
  const pagerWindow = page.getByTestId("urls-pager").locator(".pager-window");
  await expect(pagerWindow).toHaveText("1–2");
  await expect(page.getByTestId("urls-next")).toBeEnabled();
});

test("an optimizer without the URL index says so", async ({ page }) => {
  await mockAdmin(page, "pagespeed_global_admin", globalReplies(F.UNSUPPORTED));
  await openConsole(page, "pagespeed_global_admin", "#/urls");
  await ready(page);
  await expect(page.getByTestId("urls-no-support")).toContainText("This optimizer version has no URL index.");
});

test("an optimizer older than the URL index needs names the version it needs and its own", async ({ page }) => {
  await mockAdmin(page, "pagespeed_global_admin", {
    ...globalReplies(F.UNSUPPORTED),
    "v1/daemon/health": F.HEALTH_BELOW_FLOOR,
  });
  await openConsole(page, "pagespeed_global_admin", "#/urls");
  await ready(page);
  await expect(page.getByTestId("urls-no-support")).toContainText("The URL index needs optimizer 2.0.41 or newer. This one is 2.0.3.");
});

test("the list says what Stored entries counts, in words under the table", async ({ page }) => {
  await mockAdmin(page, "pagespeed_global_admin", globalReplies(F.URLS_TWO_PAGES));
  await openConsole(page, "pagespeed_global_admin", "#/urls");
  await ready(page);
  await expect(page.getByTestId("urls-entries-note")).toHaveText(
    "Stored entries: optimized variants plus the original and bookkeeping records.",
  );
});

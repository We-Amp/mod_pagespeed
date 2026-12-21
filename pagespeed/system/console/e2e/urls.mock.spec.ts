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

test("the whole index is read every minute, not on every 10 s poll; Refresh reads it at once", async ({ page }) => {
  await page.clock.install();
  const mock = await mockAdmin(page, "pagespeed_global_admin", globalReplies(F.URLS_UNSITED));
  await openConsole(page, "pagespeed_global_admin", "#/urls");
  await ready(page);
  await expect.poll(() => mock.calls("v1/daemon/cache/urls")).toBe(1);
  const health = mock.calls("v1/daemon/health");
  // Three 10 s polls: health is read again, the index is not.
  for (let i = 0; i < 3; i++) {
    await page.clock.runFor(10_000);
    await page.waitForTimeout(100);
  }
  await expect.poll(() => mock.calls("v1/daemon/health")).toBeGreaterThanOrEqual(health + 3);
  expect(mock.calls("v1/daemon/cache/urls")).toBe(1);
  // Past a minute, the next poll reads it again.
  for (let i = 0; i < 3; i++) {
    await page.clock.runFor(10_000);
    await page.waitForTimeout(100);
  }
  await expect.poll(() => mock.calls("v1/daemon/cache/urls")).toBe(2);
  // Refresh reads it at once.
  await page.getByRole("button", { name: "Refresh", exact: true }).click();
  await expect.poll(() => mock.calls("v1/daemon/cache/urls")).toBe(3);
});

test("a busy answer after the first index read is asked once more, then the list says it is not complete", async ({ page }) => {
  const busy: Reply = { status: 429, body: { error: "a request for this daemon endpoint is already in flight" } };
  let later = 0;
  const urls: Responder = (call, request) => {
    if (Number(request.url.searchParams.get("offset") ?? "0") === 0) return (F.URLS_TWO_PAGES as (c: number, r: typeof request) => Reply)(call, request);
    later += 1;
    return busy;
  };
  await mockAdmin(page, "pagespeed_global_admin", globalReplies(urls));
  await openConsole(page, "pagespeed_global_admin", "#/urls");
  await ready(page);
  // The rows read are shown, and the note says the list is not complete.
  await expect(page.getByTestId("urls-filter-note")).toHaveText(
    "The optimizer was busy before the whole index was read, so this list is not complete. The index holds 3 URLs; filter and sort apply to the first 2 URLs read.",
  );
  expect(later).toBe(2);
});

test("reads every page of the index into one list", async ({ page }) => {
  const offsets: string[] = [];
  page.on("request", (r) => {
    const u = new URL(r.url());
    if (u.pathname.endsWith("/v1/daemon/cache/urls")) offsets.push(`${u.searchParams.get("offset") ?? "0"}/${u.searchParams.get("limit")}`);
  });
  await mockAdmin(page, "pagespeed_global_admin", globalReplies(F.URLS_TWO_PAGES));
  await openConsole(page, "pagespeed_global_admin", "#/urls");
  await ready(page);
  await expect(page.getByText("https://www.example.test/", { exact: true })).toBeVisible();
  await expect(page.getByText("https://www.example.test/hero.png")).toBeVisible();
  await expect(page.getByText("http://cdn.example.test/app.js?v=2")).toBeVisible();
  await expect(page.getByTestId("urls-pager")).toContainText("1–3 of 3");
  await expect(page.getByTestId("urls-prev")).toBeDisabled();
  await expect(page.getByTestId("urls-next")).toBeDisabled();
  // Two reads in the module's largest pages, the second where the first said the index goes on.
  expect(offsets.slice(0, 2)).toEqual(["0/500", "2/500"]);
});

test("the list pages 50 rows at a time, and filter and sort cover every page of the index", async ({ page }) => {
  await mockAdmin(page, "pagespeed_global_admin", globalReplies(F.URLS_MANY));
  await openConsole(page, "pagespeed_global_admin", "#/urls");
  await ready(page);
  await expect(page.getByTestId("urls-filter-note")).toHaveText("Filter and sort apply to all 120 URLs in the index.");
  await expect(page.getByTestId("urls-pager")).toContainText("1–50 of 120");
  await expect(page.getByTestId("urls-table").locator("tbody tr")).toHaveCount(50);
  await page.getByTestId("urls-next").click();
  await expect(page.getByTestId("urls-pager")).toContainText("51–100 of 120");
  await page.getByTestId("urls-next").click();
  await expect(page.getByTestId("urls-pager")).toContainText("101–120 of 120");
  await expect(page.getByTestId("urls-next")).toBeDisabled();
  // A filter finds a row from the index's last read, and starts the list again at its first page.
  await page.getByTestId("urls-search").fill("app.js");
  await expect(page.getByTestId("urls-table").locator("tbody tr")).toHaveCount(1);
  await expect(page.getByTestId("urls-count")).toHaveText("1 of 120");
  await expect(page.getByTestId("urls-pager")).toContainText("1–1 of 1");
  await page.getByTestId("urls-search").fill("");
  // A sort orders the whole list: the script with 4 stored entries leads it.
  await page.getByRole("button", { name: "Stored entries" }).click();
  await expect(page.getByTestId("urls-pager")).toContainText("1–50 of 120");
  await expect(page.getByTestId("urls-table").locator("tbody tr").first()).toContainText("http://cdn.example.test/app.js?v=2");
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
  await expect(page.locator(".nav-item")).toHaveCount(13);
  await expect(page.getByRole("link", { name: "URLs", exact: true })).toHaveCount(0);
});

test("a per-vhost console stops asking the cache/urls leaf after its one whole_server_console_only 403", async ({ page }) => {
  const mock = await mockAdmin(page, "pagespeed_admin", F.allReplies());
  await openConsole(page, "pagespeed_admin", "#/urls");
  await ready(page);
  await expect(page.getByTestId("urls-per-vhost")).toBeVisible();
  // The first read waits for the configuration's answer, which says per-host:
  // the leaf is never asked, not even once.
  await page.waitForTimeout(7000);
  expect(mock.calls("v1/daemon/cache/urls")).toBe(0);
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
  await expect(page.getByTestId("urls-pager")).toContainText("1–3 of 3");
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
  await expect(page.getByTestId("urls-pager")).toContainText("1–3 of 3");
  await expect(page.locator("main [role='alert']")).toHaveCount(0);
  await expect(page.getByTestId("refresh-notice")).toHaveCount(0);
  // A busy answer is not a failure: the next refresh recovers on its own.
  busy = false;
  await page.getByRole("button", { name: "Refresh", exact: true }).click();
  await expect(page.getByTestId("urls-table")).toBeVisible();
  await expect(page.getByTestId("urls-pager")).toContainText("1–3 of 3");
});

test("filter and sort cover the whole index, and say so", async ({ page }) => {
  await mockAdmin(page, "pagespeed_global_admin", globalReplies(F.URLS_TWO_PAGES));
  await openConsole(page, "pagespeed_global_admin", "#/urls");
  await ready(page);
  await expect(page.getByTestId("urls-filter-note")).toHaveText("Filter and sort apply to all 3 URLs in the index.");
  await expect(page.getByTestId("urls-search")).toHaveAttribute("placeholder", "Filter URLs");
  await page.getByTestId("urls-search").fill("hero");
  await expect(page.getByTestId("urls-table")).toContainText("hero.png");
  await expect(page.getByTestId("urls-table").locator("tbody tr")).toHaveCount(1);
  await expect(page.getByTestId("urls-count")).toHaveText("1 of 3");
  // Nothing matches: the line points to the lookup below.
  await page.getByTestId("urls-search").fill("nothing-like-this");
  await expect(page.getByTestId("urls-no-match")).toHaveText(
    "No match among 3 URLs. Paste the full URL in Look up any URL below.",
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
test("Inspect a URL opens the URL's page, whether or not the list holds it", async ({ page }) => {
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
    ...globalReplies(F.URLS_MANY),
    "v1/daemon/cache/alternates": F.ALTERNATES_NOT_IN_INDEX,
  });
  await openConsole(page, "pagespeed_global_admin", "#/urls");
  await ready(page);
  await page.getByTestId("urls-search").fill("page-");
  await page.getByTestId("urls-next").click();
  await expect(page.getByTestId("urls-pager")).toContainText("51–100 of 119");
  // The view is in the address, written in place.
  await expect.poll(() => page.evaluate(() => window.location.hash)).toBe("#/urls?q=page-&offset=50");
  await page.getByRole("link", { name: "https://www.example.test/page-050.html" }).click();
  await expect(page.getByRole("heading", { level: 1, name: "https://www.example.test/page-050.html" })).toBeVisible();
  await page.getByRole("link", { name: "Back to URLs" }).click();
  await ready(page);
  await expect(page.getByTestId("urls-search")).toHaveValue("page-");
  await expect(page.getByTestId("urls-pager")).toContainText("51–100 of 119");
  await expect(page.getByTestId("urls-table").locator("tbody tr").first()).toContainText("page-050.html");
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
  await expect(page.locator(".page-subtitle")).toHaveText("URLs the optimizer holds copies for.");
  await expect(page.getByTestId("urls-purge-note")).toHaveText("A purged URL can stay in the console's URL list for a while after the purge.");
  // One pager above the table and one below, in step.
  await expect(page.getByTestId("urls-pager-top")).toContainText("1–3 of 3");
  await expect(page.getByTestId("urls-pager")).toContainText("1–3 of 3");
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

test("under a host filter the counts are of that host's rows from the whole index, and none says so", async ({ page }) => {
  // The answer here is not narrowed to the host: the host's one row is on the index's second read.
  await mockAdmin(page, "pagespeed_global_admin", globalReplies(F.URLS_TWO_PAGES));
  await openConsole(page, "pagespeed_global_admin", "#/urls?lens=cdn.example.test");
  await ready(page);
  await expect(page.getByTestId("urls-filter-note")).toHaveText("Filter and sort apply to the one URL of cdn.example.test in the index.");
  await expect(page.getByTestId("urls-table").locator("tbody tr")).toHaveCount(1);
  await expect(page.getByTestId("urls-pager").locator(".pager-window")).toHaveText("1–1 of 1");
  await page.goto(`${ORIGIN}/pagespeed_global_admin/#/urls?lens=nothing.example.test`);
  await ready(page);
  await expect(page.getByTestId("urls-none-shown")).toContainText("No URLs of nothing.example.test in the index");
  await expect(page.getByTestId("urls-table")).toHaveCount(0);
  await expect(page.getByTestId("urls-filter-note")).toHaveCount(0);
  await expect(page.getByTestId("urls-no-match")).toHaveCount(0);
  await expect(page.getByText("0–0")).toHaveCount(0);
});

test("an index whose next offset does not move on: the rows read are listed, and the note says so", async ({ page }) => {
  // The optimizer ignored hostname= and keeps answering the same first page: its total counts every host.
  await mockAdmin(page, "pagespeed_global_admin", globalReplies(F.ok({
    urls: [
      { url: "/", hostname: "www.example.test", scheme: "https", alternate_count: 3, cache_key: "https://www.example.test/" },
      { url: "/app.js", hostname: "cdn.example.test", scheme: "https", alternate_count: 1, cache_key: "https://cdn.example.test/app.js" },
    ],
    offset: 0, limit: 50, next_offset: 0, has_more: true, total: 56,
  })));
  await openConsole(page, "pagespeed_global_admin", "#/urls?lens=cdn.example.test");
  await ready(page);
  await expect(page.getByTestId("urls-pager").locator(".pager-window")).toHaveText("1–1 of 1");
  // The total counts every host, so it is not given as the host's.
  await expect(page.getByTestId("urls-filter-note")).toHaveText("Filter and sort apply to the first 2 URLs read.");
  await page.getByTestId("host-lens").getByRole("combobox", { name: "Host" }).selectOption("");
  await expect(page.getByTestId("urls-filter-note")).toHaveText("The index holds 56 URLs; filter and sort apply to the first 2 URLs read.");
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

/** Long URLs on two hosts: the host column shows, and a URL is wider than the frame leaves room for. */
const LONG_URLS: Responder = () => {
  const long = (i: number) => `/assets/images/products/category-${i}/very-long-descriptive-file-name-for-the-product-photo-${i}.jpg`;
  const urls = [
    ...Array.from({ length: 6 }, (_, i) => ({ url: long(i), hostname: "www.example.test", scheme: "https", alternate_count: i + 1, cache_key: `https://www.example.test${long(i)}` })),
    { url: long(9), hostname: "static.example.test", scheme: "https", alternate_count: 2, cache_key: `https://static.example.test${long(9)}` },
  ];
  return F.ok({ urls, offset: 0, limit: 50, next_offset: urls.length, has_more: false, total: urls.length });
};

test("at 1024 px the table fits its card, and after a sort the rows still start at the scheme", async ({ page }) => {
  await page.setViewportSize({ width: 1024, height: 768 });
  await mockAdmin(page, "pagespeed_global_admin", globalReplies(LONG_URLS));
  await openConsole(page, "pagespeed_global_admin", "#/urls");
  await ready(page);
  const frame = page.locator(".table-frame");
  const fits = () => frame.evaluate((el) => ({ scroll: el.scrollWidth, client: el.clientWidth, left: el.scrollLeft }));
  expect((await fits()).scroll).toBeLessThanOrEqual((await fits()).client);
  await page.getByRole("button", { name: /^Stored entries/ }).click();
  const after = await fits();
  expect(after.scroll).toBeLessThanOrEqual(after.client);
  expect(after.left).toBe(0);
  await expect(page.getByRole("columnheader", { name: /Stored entries/ })).toBeInViewport({ ratio: 1 });
});

test.describe("on a phone", () => {
  test.use({ viewport: { width: 390, height: 844 } });

  test("a Sort by control orders the list, and the clipped header buttons take no focus", async ({ page }) => {
    await mockAdmin(page, "pagespeed_global_admin", globalReplies(LONG_URLS));
    await openConsole(page, "pagespeed_global_admin", "#/urls");
    await ready(page);
    const select = page.getByTestId("urls-sort-phone").getByRole("combobox", { name: "Sort by" });
    await expect(select).toBeVisible();
    await select.selectOption({ label: "Stored entries, most first" });
    await expect(page.getByTestId("urls-order")).toContainText("Sorted by stored entries, most first.");
    await expect(page.getByTestId("urls-table").locator("tbody tr").first()).toContainText("category-5");
    // The header's buttons are out of the tab order; the columns keep their names.
    for (const button of await page.getByTestId("urls-table").locator("thead button").all()) {
      expect(await button.evaluate((el) => getComputedStyle(el).visibility)).toBe("hidden");
    }
    await expect(page.getByRole("columnheader", { name: "URL" })).toHaveCount(1);
  });
});

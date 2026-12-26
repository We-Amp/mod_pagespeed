// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.

// The HTML cache page: reached from Cache, not from the sidebar, and from the
// address it had as a section of Optimizer status. Self-contained
// (support/mock-admin.ts); run after build.sh.

import { expect, test, type Page } from "@playwright/test";
import * as F from "./support/fixtures";
import { mockAdmin, nextHistogramsRead, openConsole, type MockRequest, type Reply } from "./support/mock-admin";

test.use({ locale: "en-US", timezoneId: "UTC" });

async function ready(page: Page) {
  await expect(page.getByRole("heading", { level: 1, name: "HTML cache (experimental)" })).toBeVisible();
  await expect(page.locator("main .loading")).toHaveCount(0);
}

test("the page has its own sidebar entry, marked alone, and a way back to Cache", async ({ page }) => {
  await mockAdmin(page, "pagespeed_admin", F.allReplies());
  await openConsole(page, "pagespeed_admin", "#/html-cache");
  await ready(page);
  await expect(page.getByTestId("nav-html-cache")).toHaveAttribute("aria-current", "page");
  await expect(page.locator('.nav-item[aria-current="page"]')).toHaveCount(1);
  await expect(page).toHaveTitle("HTML cache (experimental) — mod_pagespeed admin console");
  await page.getByTestId("html-cache-back").click();
  await expect(page).toHaveURL(/#\/caches$/);
});

test("the address it had on Optimizer status lands on the page, and one Back leaves it", async ({ page }) => {
  await mockAdmin(page, "pagespeed_admin", F.allReplies());
  await openConsole(page, "pagespeed_admin", "#/statistics");
  await expect(page.getByRole("heading", { level: 1, name: "Statistics" })).toBeVisible();
  await page.evaluate(() => {
    location.hash = "#/optimizer?section=html-cache";
  });
  await expect(page).toHaveURL(/#\/html-cache$/);
  await ready(page);
  await expect(page.getByRole("heading", { level: 1, name: "HTML cache (experimental)" })).toBeFocused();
  await page.goBack();
  await expect(page).toHaveURL(/#\/statistics$/);
});

test("report only: what would happen, outlined, and the reasons in three lists with their own units", async ({ page }) => {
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
          // What a report-only server counts: every refusal once per response
          // (nothing is looked up), so they sum to the refused total, and
          // the remainder is what the library rejected.
          daemon_html_evaluated: 5_000,
          daemon_html_would_store: 1_150,
          daemon_html_classify_failed: 50,
          daemon_html_refused: 3_800,
          daemon_html_refused_cookie_request: 2_400,
          daemon_html_refused_method: 200,
          daemon_html_refused_private: 300,
          daemon_html_refused_no_lifetime: 900,
          daemon_html_refused_no_lifetime_absent: 600,
          daemon_html_refused_no_lifetime_no_cache: 300,
        },
      },
    },
  });
  await openConsole(page, "pagespeed_admin", "#/html-cache");
  await ready(page);
  await expect(page.getByTestId("html-cache-lead")).toHaveText("Report only. Nothing is stored or served; this page shows what would be.");
  // The totals are counters: under "All counters", closed, with what each means.
  const all = page.getByTestId("html-cache-all-counters");
  await expect(all).not.toHaveAttribute("open");
  await all.getByText("All counters").click();
  await expect(all.getByRole("row", { name: /daemon_html_would_store/ })).toContainText("1,150");
  // No lookups in report-only: no tiles; the store's whole, outlined.
  await expect(page.getByTestId("html-cache-glance")).toHaveCount(0);
  const would = page.getByTestId("html-cache-would-happen");
  await expect(would.getByRole("heading", { name: "What would happen" })).toBeVisible();
  await expect(page.getByTestId("html-cache-store-bar")).toHaveClass(/outlined/);
  await expect(page.getByTestId("html-cache-store-table").locator("tbody th")).toHaveText([
    "Would be stored",
    "The request was not eligible see 'Not eligible: why'",
    "Refused by the response",
    "Rejected by the optimizer library as a malformed call",
  ]);
  await expect(page.getByTestId("html-cache-store-table").locator("tbody td:first-of-type")).toHaveText(["1,150", "2,600", "1,200", "50"]);
  // Nothing is looked up: the request's refusals are pages, once per response, not lookups.
  const notEligible = page.getByTestId("html-cache-list-not-eligible");
  await expect(notEligible.getByRole("row", { name: /Request carries a cookie/ }).locator("td").first()).toHaveText("2,400");
  await expect(notEligible.getByRole("columnheader", { name: "Pages" })).toBeVisible();
  // The group of reasons that need nothing says so, not a lone "Expected".
  await expect(page.getByTestId("html-cache-list-not-eligible-expected").locator("caption")).toHaveText("Expected, no change needed");
  await expect(notEligible.getByRole("columnheader", { name: "Lookups" })).toHaveCount(0);
  await expect(notEligible.getByRole("columnheader", { name: "Share" })).toHaveCount(0);
  await expect(page.getByTestId("html-cache-reasons")).not.toContainText("Counted per lookup");
  await expect(page.getByTestId("html-cache-not-get")).toHaveText("Not a GET: 200 pages checked for storing.");
  // no_lifetime as its two parts, never one row.
  const notStored = page.getByTestId("html-cache-list-not-stored");
  await expect(notStored.locator('tr[data-reason="no_lifetime"]')).toHaveCount(0);
  await expect(notStored.locator('tr[data-reason="no_lifetime_absent"] td').nth(1)).toHaveText("12%");
  await expect(page.getByTestId("html-cache-top-fix")).toHaveCount(0);
  await expect(page.getByRole("heading", { level: 2, name: "What to change" })).toBeVisible();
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
  await openConsole(page, "pagespeed_admin", "#/html-cache");
  await ready(page);
  const panel = page.locator("#html-cache-report");
  await expect(page.getByTestId("html-cache-mode")).toContainText("serve-variants");
  // Past only: the causes are folded away until asked for.
  await expect(page.getByTestId("html-cache-degraded-causes")).not.toHaveAttribute("open", /.*/);
  await page.getByTestId("html-cache-degraded-causes").getByText("Possible causes").click();
  await expect(page.getByTestId("html-cache-degraded-history")).toContainText("optimizer library below 1.15");
  await expect(page.getByTestId("html-cache-degraded-history")).toContainText("the optimizer does not derive Markdown copies of stored pages");
  await expect(page.getByTestId("html-cache-degraded-history")).toContainText("the optimizer runs with agent optimization off");
  await expect(page.getByTestId("html-cache-degraded-history")).toContainText("3 requests could not use serving since the web server started or reloaded");
  await expect(page.getByTestId("html-cache-agent-optimize")).toContainText("AgentOptimize off");
  await expect(page.getByTestId("html-cache-log")).toContainText("LogDir/daemon-html");
  await expect(page.getByTestId("html-cache-warnings")).toContainText("daemon_html_epoch_write_failed");
  await page.getByTestId("html-cache-all-counters").getByText("All counters").click();
  await expect(page.getByTestId("html-cache-all-counters").getByRole("row", { name: /daemon_markdown_served\b/ })).toContainText("6");
  // The stored entry's own fall-throughs are lookups that found nothing to serve.
  await expect(panel.getByTestId("html-cache-list-lookup")).toContainText("policy_mismatch");
});

test("serve-variants: the Markdown hit rate with its misses by cause, and the grace window's serves", async ({ page }) => {
  const config = "Version: 14: on\n\nOptions\n  DaemonHtmlCache (dhc)   serve-variants\n";
  await mockAdmin(page, "pagespeed_admin", {
    ...F.allReplies(),
    config: F.ok({ config, effective_config: config }),
    stats_json: F.ok({
      variables: {
        daemon_html_evaluated: 400,
        daemon_html_stored: 120,
        daemon_markdown_served: 40,
        daemon_markdown_unconditional_hit: 32,
        daemon_markdown_unconditional_miss_no_copy: 38,
        daemon_markdown_unconditional_miss_no_page: 128,
        daemon_markdown_unconditional_miss_stale_page: 5,
        daemon_markdown_unconditional_excluded: 9,
        daemon_html_served_stale_grace_html: 14,
        daemon_html_served_stale_grace_markdown: 1,
        daemon_html_grace_refresh: 6,
      },
      maxlength: 60,
      timestamp_ms: 1_790_000_000_000,
    }),
  });
  await openConsole(page, "pagespeed_admin", "#/html-cache");
  await ready(page);
  // 32 of 32 + 38 + 128 + 5 = 203; the 9 ruled out are said apart, outside the rate.
  await expect(page.getByTestId("html-cache-markdown-rate")).toHaveText(
    "Markdown requests answered from the cache: 32 of 203 (16%); missed: no Markdown copy yet 38, no stored page 128, stored page past its lifetime 5; " +
      "9 more ruled out by the request or the configuration, not counted in the rate. Requests without If-None-Match or If-Modified-Since only, since the web server started or reloaded.",
  );
  await expect(page.getByTestId("html-cache-grace")).toHaveText(
    "Answered past their lifetime, in the grace window: 14 pages and 1 Markdown copy; 6 refreshes sent to the origin to store them again.",
  );
});

test("without Markdown requests or grace serves, neither line is shown", async ({ page }) => {
  const config = "Version: 14: on\n\nOptions\n  DaemonHtmlCache (dhc)   serve-variants\n";
  await mockAdmin(page, "pagespeed_admin", {
    ...F.allReplies(),
    config: F.ok({ config, effective_config: config }),
    stats_json: F.ok({ variables: { daemon_html_evaluated: 10, daemon_html_stored: 4 }, maxlength: 60, timestamp_ms: 1_790_000_000_000 }),
  });
  await openConsole(page, "pagespeed_admin", "#/html-cache");
  await ready(page);
  await expect(page.getByTestId("html-cache-mode")).toContainText("serve-variants");
  await expect(page.getByTestId("html-cache-markdown-rate")).toHaveCount(0);
  await expect(page.getByTestId("html-cache-grace")).toHaveCount(0);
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
  await openConsole(page, "pagespeed_admin", "#/html-cache");
  await ready(page);
  await expect(page.getByTestId("html-cache-lead")).toHaveText("Serving stored pages. 30 pages served from the cache since the web server started or reloaded.");
  // Serving pages shows the requirement is met: not repeated as if it were not.
  await expect(page.getByTestId("html-cache-requirements")).toHaveCount(0);
  const settings = page.getByTestId("html-cache-settings");
  await expect(settings.getByRole("row", { name: /Served to/ })).toContainText("every request");
  await expect(settings.getByRole("row", { name: /Maximum age/ })).toContainText("10 min");
  await expect(settings.getByRole("row", { name: /Requests with cookies/ })).toContainText("also stored and served for a page the origin marks public or s-maxage");
  await expect(settings.getByRole("row", { name: /Ignore analytics cookies/ })).toContainText("off");
  await expect(settings).toContainText("trk_*");
  // An older library was counted here, so the settings say what they need.
  await expect(page.getByTestId("html-cache-settings-library")).toContainText("need optimizer C API 1.15");
  await expect(page.getByTestId("html-cache-removed-after-write")).toHaveText(
    "Write requests that clear a stored copy (if any): 2. A request other than GET, HEAD, OPTIONS or TRACE (for example a POST, PUT or DELETE) that is answered with a status from 200 to 399 removes the stored copy of the page it names, if there is one.",
  );
  // The classes add up to the total, so they are shown.
  await expect(page.getByTestId("html-cache-served")).toContainText("known AI agents (by User-Agent) 24");
  await page.getByTestId("html-cache-all-counters").getByText("All counters").click();
  await expect(page.getByTestId("html-cache-all-counters").getByRole("row", { name: /daemon_html_would_serve_html/ })).toContainText("50");
  await expect(page.getByTestId("html-cache-variants-only-history")).toContainText("below 1.15");
  await expect(page.getByTestId("html-cache-warnings")).toContainText("daemon_html_hit_recorded");
  await expect(page.getByTestId("html-cache-list-not-eligible-fixable")).toContainText("Outside the serve scope");
  // The serve scope is the operator's choice: never the top reason to fix.
  await expect(page.getByTestId("html-cache-top-fix-value")).toHaveText("None");
  await expect(page.getByTestId("html-cache-fresh-changed")).toHaveText(
    "Stored again with another body inside the origin's own lifetime: 5. The origin sent a different page before the lifetime it declared had run out.",
  );
});

test("stored again with another body, as many as the capped lookups: said to be the pages the maximum age expired", async ({ page }) => {
  const config = ["Version: 15: on", "", "Options", "  DaemonHtmlCache (dhc)   serve-cached-html", "  DaemonHtmlCacheMaxAge (dhcma)   600", ""].join("\n");
  await mockAdmin(page, "pagespeed_admin", {
    ...F.allReplies(),
    config: F.ok({ config, effective_config: config }),
    stats_json: F.ok({
      variables: {
        daemon_html_evaluated: 1_300,
        daemon_html_stored: 1_250,
        daemon_html_served_html: 30,
        daemon_html_fallthrough_capped: 1_205,
        daemon_html_fresh_body_changed: 1_205,
      },
      maxlength: 60,
      timestamp_ms: 1_790_000_000_000,
    }),
  });
  await openConsole(page, "pagespeed_admin", "#/html-cache");
  await ready(page);
  await expect(page.getByTestId("html-cache-fresh-changed")).toHaveText(
    "Stored again with another body inside the origin's own lifetime: 1,205, as many as the pages older than the maximum age, so most likely those: fetched again once the maximum age expired them, the origin sent another body. Without the maximum age the older copy would have been served until the origin's lifetime ran out.",
  );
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
  await openConsole(page, "pagespeed_admin", "#/html-cache");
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
  await openConsole(page, "pagespeed_admin", "#/html-cache");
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
  await openConsole(page, "pagespeed_admin", "#/html-cache");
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
  await openConsole(page, "pagespeed_admin", "#/html-cache");
  await ready(page);
  await page.getByTestId("html-cache-breaker-rearm").click();
  await expect(page.getByTestId("html-cache-breaker-rearm-result")).toHaveText(
    "Re-arm failed: HTTP 403: denied by an access rule",
  );
  await expect(page.getByTestId("breaker-rearm-refused")).toHaveCount(0);
});

test("off: the lead line and a way to turn it on, nothing else to read", async ({ page }) => {
  await mockAdmin(page, "pagespeed_admin", F.allReplies());
  await openConsole(page, "pagespeed_admin", "#/html-cache");
  await ready(page);
  const lead = page.getByTestId("html-cache-lead");
  await expect(lead).toHaveText("Off. How to turn the HTML cache on");
  await expect(lead.getByRole("link", { name: "How to turn the HTML cache on" })).toHaveAttribute("href", /\/docs\/html-cache\/$/);
  await expect(page.getByTestId("html-cache-requirements")).toHaveCount(0);
  await expect(page.getByTestId("html-cache-settings")).toHaveCount(0);
});

test("the served classes show beside the lead's total within read drift, with no line far off it", async ({ page }) => {
  const config = "Version: 15: on\n\nOptions\n  DaemonHtmlCache (dhc)   serve-cached-html\n";
  let total = 31;
  await mockAdmin(page, "pagespeed_admin", {
    ...F.allReplies(),
    config: F.ok({ config, effective_config: config }),
    // The classes read one answer behind the total: within drift. Then far off it.
    stats_json: () =>
      F.ok({ variables: { daemon_html_served_html: total, daemon_html_served_html_c3: 24, daemon_html_served_html_unclassed: 6 }, maxlength: 60, timestamp_ms: 1_790_000_000_000 }),
  });
  await openConsole(page, "pagespeed_admin", "#/html-cache");
  await ready(page);
  await expect(page.getByTestId("html-cache-served")).toHaveText(
    "Every stored-page answer, HEAD requests included, by class of request: signed AI agents 0; known AI agents (by User-Agent) 24; Markdown preference, no copy sent 0; other requests 6.",
  );
  total = 60;
  await page.getByRole("button", { name: "Refresh", exact: true }).click();
  await expect(page.getByTestId("html-cache-lead")).toContainText("60 pages");
  await expect(page.getByTestId("html-cache-served")).toHaveCount(0);
});

// ── At a glance, outcomes, by who asked, the reason lists ─────────────────

const SERVE_CACHED = "Version: 15: on\n\nOptions\n  DaemonHtmlCache (dhc)   serve-cached-html\n";

/** A histogram in the leaf's JSON shape: `fast` samples at 5 ms, `slow` at 150 ms. */
function hist(name: string, fast: number, slow = 0) {
  const buckets = [
    ...(fast > 0 ? [{ start: 5_000, limit: 5_100, count: fast }] : []),
    ...(slow > 0 ? [{ start: 150_000, limit: 160_000, count: slow }] : []),
  ];
  const count = fast + slow;
  return { name, count, avg: 0, stddev: 0, min: 5_000, median: null, max: 155_000, p90: null, p95: null, p99: null, buckets };
}

/** The six HTML histograms, the class split, Markdown answers; `more` adds served agent pages (a later read). */
function outcomeHistograms(more = 0, markdown = 0) {
  return F.ok({
    histograms: [
      hist("daemon_html_latency_served_agent_us", 80 + more),
      hist("daemon_html_latency_served_browser_us", 180, 20),
      hist("daemon_html_latency_miss_agent_us", 40, 20),
      hist("daemon_html_latency_miss_browser_us", 100, 25),
      hist("daemon_html_latency_ineligible_us", 225),
      hist("daemon_html_latency_uncached_us", 15),
      hist("daemon_html_latency_ineligible_agent_us", 90),
      hist("daemon_html_latency_ineligible_browser_us", 135),
      hist("daemon_html_latency_uncached_agent_us", 5),
      hist("daemon_html_latency_uncached_browser_us", 10),
      ...(markdown > 0 ? [hist("daemon_html_latency_markdown_served_us", markdown)] : []),
    ],
  });
}

function servingStats(extra: Record<string, number> = {}) {
  return F.ok({
    variables: {
      daemon_html_latency_since_ms: 1_789_990_000_000,
      daemon_html_evaluated: 1_000,
      daemon_html_refused: 700,
      daemon_html_stored: 250,
      daemon_html_served_html: 280,
      daemon_html_refused_cookie_request: 900,
      daemon_html_refused_private: 50,
      daemon_html_refused_no_lifetime: 90,
      daemon_html_refused_no_lifetime_absent: 60,
      daemon_html_refused_no_lifetime_no_cache: 30,
      daemon_html_refused_vary: 20,
      daemon_html_fallthrough_absent: 300,
      daemon_html_fallthrough_stale: 100,
      daemon_html_fallthrough_method: 7,
      ...extra,
    },
    maxlength: 60,
    timestamp_ms: 1_790_000_000_000,
  });
}

test("in forced colours the who-asked swatches have patterns no outcome part has", async ({ page }) => {
  await page.emulateMedia({ forcedColors: "active" });
  await mockAdmin(page, "pagespeed_admin", {
    ...F.allReplies(),
    config: F.ok({ config: SERVE_CACHED, effective_config: SERVE_CACHED }),
    stats_json: servingStats({ daemon_html_fallthrough_scope: 3, daemon_html_refused_method: 40 }),
    histograms: outcomeHistograms(0, 1),
  });
  await page.setViewportSize({ width: 390, height: 844 });
  await openConsole(page, "pagespeed_admin", "#/html-cache");
  await expect(page.getByTestId("html-cache-class-legend")).toBeVisible();
  const look = (loc: ReturnType<typeof page.locator>) =>
    loc.evaluateAll((els) => els.map((el) => { const cs = getComputedStyle(el); return `${cs.backgroundColor} ${cs.backgroundImage} ${cs.boxShadow}`; }));
  const who = await look(page.getByTestId("html-cache-class-table").locator(".split-swatch"));
  const outcomes = await look(page.getByTestId("html-cache-class-legend").locator(".split-swatch"));
  expect(who).toHaveLength(2);
  expect(outcomes).toHaveLength(4);
  expect(new Set([...who, ...outcomes]).size).toBe(6);
});

test("a per-host console with verified signers below: 'none seen' is this host's, and counts apart from the card", async ({ page }) => {
  await mockAdmin(page, "pagespeed_admin", {
    ...F.allReplies(),
    config: F.ok({ config: SERVE_CACHED, effective_config: SERVE_CACHED, scope: "vhost", host: "www.example.test:80" }),
    stats_json: servingStats({}),
    histograms: outcomeHistograms(0, 1),
    web_bot_auth_signers: F.ok({
      counting: true,
      exact: false,
      scope: "server",
      verified_total: "1-99",
      signers: [{ signer: "agent-a.example", directory: "agent-a.example", count: "1-99" }],
      unknown_signer_total: "0",
    }),
  });
  await openConsole(page, "pagespeed_admin", "#/html-cache");
  await ready(page);
  await expect(page.getByTestId("signed-agents")).toBeVisible();
  const none = page.getByTestId("html-cache-signed-none");
  await expect(none).toContainText("Signatures are not checked on this host, so no agent counts as signed here.");
  await expect(none).toContainText(
    "This row counts HTML pages looked up since the web server started or reloaded; the Signed agents card below counts every verified request on the whole server.",
  );
});

test("at a glance: hit rate with its base, answers under 100 ms, stores, and the top reason to fix", async ({ page }) => {
  const mock = await mockAdmin(page, "pagespeed_admin", {
    ...F.allReplies(),
    config: F.ok({ config: SERVE_CACHED, effective_config: SERVE_CACHED }),
    // 3 lookups outside the serve scope, and the store's refusal of 40 answers to a POST.
    stats_json: servingStats({ daemon_html_fallthrough_scope: 3, daemon_html_refused_method: 40 }),
    histograms: outcomeHistograms(0, 1),
  });
  // A window where the outcomes are drawn as bars (the flow has its own spec).
  await page.setViewportSize({ width: 1024, height: 900 });
  await openConsole(page, "pagespeed_admin", "#/html-cache");
  await ready(page);
  const hit = page.getByTestId("html-cache-hit-rate");
  // 280 served of 465 looked up.
  await expect(hit.getByTestId("html-cache-hit-rate-value")).toHaveText("60%");
  await expect(hit).toContainText("280 of 465 timed pages looked up");
  await expect(hit.getByTestId("html-cache-hit-rate-value")).toHaveAttribute("data-base", "timed pages looked up");
  await expect(page.getByTestId("html-cache-under-100-value")).toHaveText("93%");
  await expect(page.getByTestId("html-cache-stored-value")).toHaveText("250 times");
  await expect(page.getByTestId("html-cache-stored")).toContainText("25% of 1,000 pages checked for storing");
  await expect(page.getByTestId("html-cache-top-fix-value")).toHaveText("No caching header");
  // The whole: four parts that sum to the six histograms; Markdown answers outside it.
  const parts = page.getByTestId("html-cache-outcome-table").locator("tbody tr");
  await expect(parts.locator("td:first-of-type")).toHaveText(["280", "185", "225", "15"]);
  await expect(page.getByTestId("html-cache-outcome-bar").locator("[data-part]")).toHaveCount(4);
  // Each bar is one image, its table the twin: no tab stops in the bars.
  await expect(page.getByTestId("html-cache-outcome-bar")).toHaveAttribute("role", "img");
  await expect(page.getByTestId("html-cache-outcome-bar")).toHaveAttribute("aria-label", /^What the HTML cache decided: 705 HTML pages answered\. Served from the cache: 280 \(40%\); /);
  await expect(page.locator('#html-cache-report [data-chart="segmented"] [tabindex]')).toHaveCount(0);
  // The lists' hidden bar head is short; the scale is said once, under the list.
  await expect(page.getByTestId("html-cache-list-not-eligible").locator("th.bar-head").first()).toHaveText("Bar");
  await expect(page.getByTestId("html-cache-markdown-note")).toHaveText(
    "Not in these figures: 1 Markdown answer sent from the cache. It is sent as stored and is not rewritten.",
  );
  // By who asked.
  await expect(page.getByTestId("hit-rate-agents").locator("td").first()).toHaveText("57%");
  // The per-class bars carry one key: each of their four colours named.
  await expect(page.getByTestId("html-cache-class-outcome-agents")).toBeVisible();
  await expect(page.getByTestId("html-cache-class-legend").locator(".legend-item")).toHaveText([
    "Served from the cache",
    "Looked up, not served",
    "Not eligible",
    "Not looked up",
  ]);
  // Its own heading; a key that repeats the bars' names is not read out twice.
  await expect(page.getByRole("heading", { name: "What happened, by who asked" })).toBeVisible();
  await expect(page.getByTestId("html-cache-class-legend")).toHaveAttribute("aria-hidden", "true");
  // The who-asked colours are never an outcome's: no class is shared between the two keys.
  const classesOf = (loc: ReturnType<typeof page.locator>) =>
    loc.evaluateAll((els) => els.flatMap((el) => [...el.classList].filter((c) => /^(part|who)-/.test(c))));
  const who = new Set(await classesOf(page.getByTestId("html-cache-class-table").locator(".split-swatch")));
  const outcomes = new Set(await classesOf(page.getByTestId("html-cache-class-legend").locator(".split-swatch")));
  expect([...who].sort()).toEqual(["who-agents", "who-others"]);
  expect([...who].filter((c) => outcomes.has(c))).toEqual([]);
  await expect(page.getByTestId("hit-rate-others").locator("td").first()).toHaveText("62%");
  await expect(page.getByTestId("hit-rate-agents").locator("th")).toHaveText("Known AI agents (by User-Agent)");
  await expect(page.getByTestId("html-cache-signed-none")).toContainText("Signed AI agents: none seen.");
  // Not stored: four parts that sum to its base; the rows' bars on the share scale of that base.
  await expect(page.getByTestId("html-cache-store-table").locator("tbody td:first-of-type")).toHaveText(["250", "540", "160", "50"]);
  const vary = page.getByTestId("html-cache-list-not-stored").locator('tr[data-reason="vary"]');
  await expect(vary.locator("td").nth(1)).toHaveText("2%");
  await expect(vary.locator(".bar-cell .bar-fill")).toHaveAttribute("data-width", "2");
  await expect(page.getByTestId("html-cache-list-lookup").locator('tr[data-reason="absent"] td').nth(1)).toHaveText("75%");
  // The library's "not a GET" after a lookup is a lookup row with no line of its own; the
  // store's refusal of a POST's answer is pages, which the server never looks up.
  await expect(page.getByTestId("html-cache-list-not-eligible").locator('tr[data-reason="method"]')).toHaveText(/^Not a GET\s*method\s*7/);
  await expect(page.getByTestId("html-cache-list-not-eligible").locator('tr[data-reason="method"]')).not.toContainText("Not looked up");
  await expect(page.getByTestId("html-cache-not-get")).toHaveText(
    "Not a GET: 40 pages checked for storing. Methods other than GET or HEAD are not looked up; those are in 'Not looked up' above.",
  );
  await expect(page.getByTestId("html-cache-lookup-note")).toHaveText(
    "Counted per lookup. A page can be looked up more than once, so this is more than the 185 pages above.",
  );
  // One read of the page's own histograms, by name.
  expect(mock.calls("histograms")).toBe(1);
});

test("the histograms are read once a minute, by name, and the time range scopes only the histogram figures", async ({ page }) => {
  const urls: string[] = [];
  await page.clock.install({ time: 1_790_000_000_000 });
  await page.clock.pauseAt(1_790_000_001_000);
  const mock = await mockAdmin(page, "pagespeed_admin", {
    ...F.allReplies(),
    config: F.ok({ config: SERVE_CACHED, effective_config: SERVE_CACHED }),
    stats_json: servingStats(),
    histograms: (n, request) => {
      urls.push(request.url.search);
      return outcomeHistograms(n === 0 ? 0 : 20);
    },
  });
  await openConsole(page, "pagespeed_admin", "#/html-cache");
  await ready(page);
  await expect(page.getByTestId("html-cache-hit-rate-value")).toHaveText("60%");
  await page.clock.runFor(30_000);
  expect(urls).toHaveLength(1);
  await nextHistogramsRead(page, mock, 30_000);
  expect(urls).toHaveLength(2);
  expect(decodeURIComponent(urls[0])).toContain("names=daemon_html_latency_served_agent_us,");
  expect(decodeURIComponent(urls[0])).toContain("daemon_html_latency_uncached_browser_us");
  // Since start: 300 of 485; the last minutes: only the 20 served pages added.
  await expect(page.getByTestId("html-cache-hit-rate-value")).toHaveText("62%");
  await expect(page.getByTestId("html-cache-lookup-note")).toBeVisible();
  await expect(page.getByTestId("html-cache-stored-since")).toHaveCount(0);
  await page.getByRole("button", { name: "Last 5 minutes" }).click();
  await expect(page.getByTestId("html-cache-hit-rate-value")).toHaveText("100%");
  await expect(page.getByTestId("html-cache-hit-rate")).toContainText("20 of 20 timed pages looked up");
  await expect(page.getByTestId("html-cache-under-100-value")).toHaveText("Too few pages yet");
  // How many it needs, and how many it has.
  await expect(page.getByTestId("html-cache-under-100-base")).toHaveText("Shown from 100 timed pages served from the cache; 20 so far.");
  // Tiles 3 and 4 and the lists come from the statistics, whatever the range, and say so.
  await expect(page.getByTestId("html-cache-stored-value")).toHaveText("250 times");
  await expect(page.getByTestId("html-cache-top-fix-value")).toHaveText("No caching header");
  for (const id of ["html-cache-stored-since", "html-cache-top-fix-since", "html-cache-reasons-since"]) {
    await expect(page.getByTestId(id)).toHaveText("Since the web server started or reloaded.");
  }
  // No sentence compares the lookups since start with the pages of the last minutes.
  await expect(page.getByTestId("html-cache-lookup-note")).toHaveCount(0);
});

test("no fixable reason: the top reason reads None, and the lists are 'Why pages were not served or stored'", async ({ page }) => {
  await mockAdmin(page, "pagespeed_admin", {
    ...F.allReplies(),
    config: F.ok({ config: SERVE_CACHED, effective_config: SERVE_CACHED }),
    stats_json: servingStats({ daemon_html_refused_no_lifetime_absent: 0, daemon_html_refused_no_lifetime: 30 }),
    histograms: outcomeHistograms(),
  });
  await openConsole(page, "pagespeed_admin", "#/html-cache");
  await ready(page);
  await expect(page.getByTestId("html-cache-top-fix-value")).toHaveText("None");
  await expect(page.getByTestId("html-cache-top-fix")).toContainText("No row below is something this console suggests changing.");
  await expect(page.getByRole("heading", { level: 2, name: "Why pages were not served or stored" })).toBeVisible();
  await expect(page.getByTestId("html-cache-markdown-note")).toHaveCount(0);
});

test("a tripped breaker: the lead says serving is stopped, never 'Serving stored pages'", async ({ page }) => {
  await mockAdmin(page, "pagespeed_admin", {
    ...F.allReplies(),
    config: F.ok({ config: SERVE_CACHED, effective_config: SERVE_CACHED }),
    stats_json: servingStats(),
    histograms: outcomeHistograms(),
    html_cache_breaker: F.ok({
      available: true,
      persisted: true,
      state: "content",
      mode: "report-only",
      unreadable: false,
      record: { generation: "3", state: "content", counter: "daemon_html_hit_forbidden_header", trip_time_s: 1790000000 },
      write_pending: false,
    }),
  });
  await openConsole(page, "pagespeed_admin", "#/html-cache");
  await ready(page);
  await expect(page.getByTestId("html-cache-breaker")).toBeVisible();
  await expect(page.getByTestId("html-cache-lead")).toHaveText(
    "Not serving: the circuit breaker is tripped. 280 pages were served from the cache since the web server started or reloaded.",
  );
  // The breaker's lines keep their spaces.
  await expect(page.getByTestId("html-cache-breaker")).toContainText("daemon_html_hit_forbidden_header since");
});

/** A hit-path trip of the breaker: the site is capped at serve-variants. */
const HIT_PATH_TRIP = F.ok({
  available: true,
  persisted: true,
  state: "hit-path",
  mode: "serve-variants",
  unreadable: false,
  record: { generation: "3", state: "hit-path", counter: "daemon_html_hit_forbidden_header", trip_time_s: 1790000000 },
  write_pending: false,
});

test("a hit-path trip in serve-cached-html: stored pages stop, Markdown copies are still served", async ({ page }) => {
  await mockAdmin(page, "pagespeed_admin", {
    ...F.allReplies(),
    config: F.ok({ config: SERVE_CACHED, effective_config: SERVE_CACHED }),
    stats_json: servingStats(),
    histograms: outcomeHistograms(),
    html_cache_breaker: HIT_PATH_TRIP,
  });
  await openConsole(page, "pagespeed_admin", "#/html-cache");
  await ready(page);
  await expect(page.getByTestId("html-cache-breaker")).toBeVisible();
  await expect(page.getByTestId("html-cache-lead")).toHaveText(
    "Not serving stored pages: the circuit breaker is tripped. Markdown copies are still served. 280 pages were served from the cache since the web server started or reloaded.",
  );
});

test("a hit-path trip in serve-variants changes nothing that mode serves: no 'Not serving' lead", async ({ page }) => {
  const variants = "Version: 15: on\n\nOptions\n  DaemonHtmlCache (dhc)   serve-variants\n";
  await mockAdmin(page, "pagespeed_admin", {
    ...F.allReplies(),
    config: F.ok({ config: variants, effective_config: variants }),
    stats_json: servingStats(),
    histograms: outcomeHistograms(),
    html_cache_breaker: HIT_PATH_TRIP,
  });
  await openConsole(page, "pagespeed_admin", "#/html-cache");
  await ready(page);
  await expect(page.getByTestId("html-cache-breaker")).toBeVisible();
  await expect(page.getByTestId("html-cache-mode")).toContainText("serve-variants");
  await expect(page.locator("#html-cache-report")).not.toContainText("Not serving");
});

/** Long settings, a gap and every reason, for the narrow-screen checks. */
function longServing(): ReturnType<typeof F.allReplies> {
  const config = [
    "Version: 15: on",
    "",
    "Options",
    "  DaemonHtmlCache (dhc)   serve-cached-html",
    "  DaemonHtmlCacheServeScope (dhcss)   all",
    "  DaemonHtmlCacheCredentialed (dhccr)   explicit-public",
    "  DaemonHtmlCacheIgnoreCookie (dhcic)   cc_consent trk_* a_rather_long_cookie_name_for_the_test another_long_cookie_name",
    "",
  ].join("\n");
  return {
    ...F.allReplies(),
    config: F.ok({ config, effective_config: config }),
    stats_json: servingStats({ daemon_html_serve_gap_logdir_unset: 1_789_999_990, daemon_html_fallthrough_scope: 40 }),
    histograms: outcomeHistograms(0, 1),
  };
}

for (const width of [390, 320]) {
  test(`serving, at ${width} px with long settings and every counter open: nothing widens the page`, async ({ page }) => {
    await page.setViewportSize({ width, height: 800 });
    await mockAdmin(page, "pagespeed_admin", longServing());
    await openConsole(page, "pagespeed_admin", "#/html-cache");
    await ready(page);
    await expect(page.getByTestId("html-cache-settings")).toBeVisible();
    // No older library was counted: the settings do not repeat a requirement this server meets.
    await expect(page.getByTestId("html-cache-settings-library")).toHaveCount(0);
    await page.getByTestId("html-cache-all-counters").getByText("All counters").click();
    await expect(page.getByTestId("html-cache-all-counters").getByRole("row", { name: /daemon_html_latency_since_ms/ })).toBeVisible();
    const overflow = await page.evaluate(() => document.documentElement.scrollWidth - document.documentElement.clientWidth);
    expect(overflow).toBeLessThanOrEqual(0);
  });
}

test("a counter that holds a time reads as a date and a time", async ({ page }) => {
  await mockAdmin(page, "pagespeed_admin", longServing());
  await openConsole(page, "pagespeed_admin", "#/html-cache");
  await ready(page);
  await page.getByTestId("html-cache-all-counters").getByText("All counters").click();
  await expect(page.getByTestId("html-cache-all-counters").getByRole("row", { name: /daemon_html_latency_since_ms/ }).locator("td").nth(1)).toHaveText(/^\d{4}-\d\d-\d\d \d\d:\d\d$/);
});

/** The page's figures and their column heads that run over more than one line. */
function brokenFigures(page: Page): Promise<string[]> {
  return page.evaluate(() =>
    [...document.querySelectorAll("main .num")]
      .filter((el) => {
        if ((el.textContent ?? "").trim() === "") return false;
        const range = document.createRange();
        range.selectNodeContents(el);
        const tops = new Set([...range.getClientRects()].filter((r) => r.width > 0).map((r) => Math.round(r.top)));
        return tops.size > 1;
      })
      .map((el) => (el.textContent ?? "").trim()),
  );
}

/** Figures of a busy server's size: five digits in every table and list. */
function busyServing(): ReturnType<typeof F.allReplies> {
  const big = (name: string, fast: number, slow = 0) => ({
    name,
    count: fast + slow,
    avg: 0,
    stddev: 0,
    min: 5_000,
    median: null,
    max: 155_000,
    p90: null,
    p95: null,
    p99: null,
    buckets: [...(fast > 0 ? [{ start: 5_000, limit: 5_100, count: fast }] : []), ...(slow > 0 ? [{ start: 150_000, limit: 160_000, count: slow }] : [])],
  });
  return {
    ...F.allReplies(),
    config: F.ok({ config: SERVE_CACHED, effective_config: SERVE_CACHED }),
    stats_json: servingStats({
      daemon_html_evaluated: 42_654,
      daemon_html_refused: 29_464,
      daemon_html_stored: 12_877,
      daemon_html_served_html: 26_552,
      daemon_html_refused_cookie_request: 50_000,
      daemon_html_refused_private: 30_000,
      daemon_html_refused_no_lifetime: 12_345,
      daemon_html_refused_no_lifetime_absent: 12_345,
      daemon_html_refused_no_lifetime_no_cache: 0,
      daemon_html_fallthrough_absent: 50_000,
      daemon_html_fallthrough_stale: 12_345,
    }),
    histograms: F.ok({
      histograms: [
        big("daemon_html_latency_served_agent_us", 12_552),
        big("daemon_html_latency_served_browser_us", 13_000, 1_000),
        big("daemon_html_latency_miss_agent_us", 6_000, 1_000),
        big("daemon_html_latency_miss_browser_us", 10_000, 1_558),
        big("daemon_html_latency_ineligible_us", 23_375),
        big("daemon_html_latency_uncached_us", 11_574),
        big("daemon_html_latency_ineligible_agent_us", 9_375),
        big("daemon_html_latency_ineligible_browser_us", 14_000),
        big("daemon_html_latency_uncached_agent_us", 1_574),
        big("daemon_html_latency_uncached_browser_us", 10_000),
      ],
    }),
  };
}

for (const width of [390, 320, 1440]) {
  test(`at ${width} px no figure and no column head of a figure breaks over two lines`, async ({ page }) => {
    await page.setViewportSize({ width, height: 900 });
    await mockAdmin(page, "pagespeed_admin", busyServing());
    await openConsole(page, "pagespeed_admin", "#/html-cache");
    await ready(page);
    // The flow at 1440 px, the bars below it: the same figures either way.
    await expect(page.getByTestId(width < 1000 ? "html-cache-outcome-table" : "html-cache-flow")).toContainText("26,552");
    await expect(page.getByTestId("html-cache-list-not-stored")).toContainText("30,000");
    expect(await brokenFigures(page)).toEqual([]);
    expect(await page.evaluate(() => document.documentElement.scrollWidth - document.documentElement.clientWidth)).toBeLessThanOrEqual(0);
  });

  test(`at ${width} px every row of a reason list draws one bar`, async ({ page }) => {
    await page.setViewportSize({ width, height: 900 });
    await mockAdmin(page, "pagespeed_admin", busyServing());
    await openConsole(page, "pagespeed_admin", "#/html-cache");
    await ready(page);
    const rows = page.locator(".ranked-table tbody tr");
    expect(await rows.count()).toBeGreaterThan(0);
    for (const row of await rows.all()) {
      await expect(row.locator(".bar-track:visible")).toHaveCount(1);
    }
    // On a phone the bar is under the reason; from 640 px it has its own column.
    if (width < 640) await expect(page.locator(".ranked-table .bar-cell:visible")).toHaveCount(0);
    else await expect(page.locator(".ranked-table .phone-bar:visible")).toHaveCount(0);
  });
}

for (const width of [390, 320]) {
  test(`at ${width} px the speed bands and the hit rate by who asked are on screen, with no sideways scroll`, async ({ page }) => {
    await page.setViewportSize({ width, height: 900 });
    await mockAdmin(page, "pagespeed_admin", busyServing());
    await openConsole(page, "pagespeed_admin", "#/html-cache");
    await ready(page);
    for (const id of ["latency-bands", "html-cache-class-table"]) {
      const table = page.getByTestId(id);
      await expect(table).toBeVisible();
      // The frame does not scroll, so it is no tab stop and no landmark.
      const frame = table.locator("xpath=..");
      expect(await frame.evaluate((el) => el.scrollWidth - el.clientWidth), id).toBeLessThanOrEqual(1);
      await expect(frame).not.toHaveAttribute("tabindex");
      await expect(frame).not.toHaveAttribute("role");
      const box = (await frame.boundingBox())!;
      for (const cell of await table.locator("tbody td.num").all()) {
        const b = (await cell.boundingBox())!;
        expect(b.x + b.width, `${id}: ${await cell.innerText()}`).toBeLessThanOrEqual(box.x + box.width + 1);
      }
    }
    // Each figure carries its column's name above it on a phone.
    const under100 = page.getByTestId("latency-band-served-all").locator("td.num").nth(1);
    expect(await under100.evaluate((el) => getComputedStyle(el, "::before").content)).toContain("Under 100 ms");
    const hit = page.getByTestId("html-cache-class-table").locator("tbody td.num").first();
    expect(await hit.evaluate((el) => getComputedStyle(el, "::before").content)).toContain("HTML cache hit rate");
  });
}

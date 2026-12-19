// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.

// The HTML cache page: reached from Cache, not from the sidebar, and from the
// address it had as a section of Optimizer status. Self-contained
// (support/mock-admin.ts); run after build.sh.

import { expect, test, type Page } from "@playwright/test";
import * as F from "./support/fixtures";
import { mockAdmin, openConsole, type MockRequest, type Reply } from "./support/mock-admin";

test.use({ locale: "en-US", timezoneId: "UTC" });

async function ready(page: Page) {
  await expect(page.getByRole("heading", { level: 1, name: "HTML cache (experimental)" })).toBeVisible();
  await expect(page.locator("main .loading")).toHaveCount(0);
}

test("the page lives under Cache: no sidebar entry of its own, Cache marked current, and a way back", async ({ page }) => {
  await mockAdmin(page, "pagespeed_admin", F.allReplies());
  await openConsole(page, "pagespeed_admin", "#/html-cache");
  await ready(page);
  await expect(page.getByTestId("nav-html-cache")).toHaveCount(0);
  await expect(page.getByTestId("nav-cache")).toHaveAttribute("aria-current", "page");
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
  await openConsole(page, "pagespeed_admin", "#/html-cache");
  await ready(page);
  await expect(page.getByTestId("html-cache-lead")).toHaveText("Report only. Nothing is stored or served; the counts below show what would be.");
  // The totals are counters: under "All counters", closed, with what each means.
  const all = page.getByTestId("html-cache-all-counters");
  await expect(all).not.toHaveAttribute("open");
  await all.getByText("All counters").click();
  await expect(all.getByRole("row", { name: /daemon_html_would_store/ })).toContainText("1,200");
  const store = page.getByTestId("html-cache-reasons");
  // A code without words prints as the code; a known one in words.
  await expect(store).toContainText("no_lifetime");
  await expect(store).not.toContainText("request carries a cookie");
  const lookup = page.getByTestId("html-cache-lookup-reasons");
  await expect(lookup).toContainText("request carries a cookie");
  await expect(lookup).toContainText("Responses and lookups");
  await expect(page.getByTestId("html-cache-lookup-note")).toContainText("more than the Refused total");
  await expect(page.getByTestId("html-cache-refused-lookup-reasons")).toHaveText("Refused at the store for a reason in the table below: 2,900");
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
  await expect(page.getByTestId("html-cache-degraded-history")).toContainText("optimizer library below 1.15");
  await expect(page.getByTestId("html-cache-degraded-history")).toContainText("the optimizer is not in a Markdown mode");
  await expect(page.getByTestId("html-cache-degraded-history")).toContainText("the optimizer runs with agent optimization off");
  await expect(page.getByTestId("html-cache-degraded-history")).toContainText("3 requests could not use serving since the web server started");
  await expect(page.getByTestId("html-cache-agent-optimize")).toContainText("AgentOptimize off");
  await expect(page.getByTestId("html-cache-log")).toContainText("LogDir/daemon-html");
  await expect(page.getByTestId("html-cache-warnings")).toContainText("daemon_html_epoch_write_failed");
  await page.getByTestId("html-cache-all-counters").getByText("All counters").click();
  await expect(page.getByTestId("html-cache-all-counters").getByRole("row", { name: /daemon_markdown_served\b/ })).toContainText("6");
  await expect(panel.getByRole("table", { name: /Fall-throughs to the origin page/ })).toContainText("stored copy expired");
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
  await openConsole(page, "pagespeed_admin", "#/html-cache");
  await ready(page);
  await expect(page.getByTestId("html-cache-lead")).toHaveText("Serving stored pages. 30 pages served from the cache since the web server started.");
  await expect(page.getByTestId("html-cache-requirements")).toHaveText("Needs AgentOptimize on and optimizer library 1.15 or newer.");
  const settings = page.getByTestId("html-cache-settings");
  await expect(settings.getByRole("row", { name: /Served to/ })).toContainText("every request");
  await expect(settings.getByRole("row", { name: /Maximum age/ })).toContainText("10 min");
  await expect(settings.getByRole("row", { name: /Requests with cookies/ })).toContainText("also stored and served for a page the origin marks public or s-maxage");
  await expect(settings.getByRole("row", { name: /Ignore analytics cookies/ })).toContainText("off");
  await expect(settings).toContainText("trk_*");
  await expect(page.getByTestId("html-cache-removed-after-write")).toHaveText(
    "Removed after a write request: 2. A POST, PUT or DELETE to a page removes its stored copy.",
  );
  // The classes add up to the total, so they are shown.
  await expect(page.getByTestId("html-cache-served")).toContainText("agent user-agent tokens 24");
  await page.getByTestId("html-cache-all-counters").getByText("All counters").click();
  await expect(page.getByTestId("html-cache-all-counters").getByRole("row", { name: /daemon_html_would_serve_html/ })).toContainText("50");
  await expect(page.getByTestId("html-cache-variants-only-history")).toContainText("below 1.15");
  await expect(page.getByTestId("html-cache-warnings")).toContainText("daemon_html_hit_recorded");
  await expect(page.locator("#html-cache-report").getByRole("table", { name: /Fall-throughs on the stored entry/ })).toContainText("scope");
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

test("a served split that does not add up to its total shows the total only", async ({ page }) => {
  const config = "Version: 15: on\n\nOptions\n  DaemonHtmlCache (dhc)   serve-cached-html\n";
  await mockAdmin(page, "pagespeed_admin", {
    ...F.allReplies(),
    config: F.ok({ config, effective_config: config }),
    // One HEAD answer: in the total, in no class.
    stats_json: F.ok({ variables: { daemon_html_served_html: 31, daemon_html_served_html_c3: 24, daemon_html_served_html_unclassed: 6 }, maxlength: 60, timestamp_ms: 1_790_000_000_000 }),
  });
  await openConsole(page, "pagespeed_admin", "#/html-cache");
  await ready(page);
  await expect(page.getByTestId("html-cache-served")).toHaveText("Stored pages served: 31.");
});

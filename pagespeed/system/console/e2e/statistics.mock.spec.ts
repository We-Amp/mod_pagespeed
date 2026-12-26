// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.

import { expect, test } from "@playwright/test";
import { mockAdmin, openConsole } from "./support/mock-admin";
import * as F from "./support/fixtures";

test.use({ locale: "en-US", timezoneId: "UTC" });

test("shows when the counters were last refreshed", async ({ page }) => {
  await mockAdmin(page, "pagespeed_admin", { config: F.CONFIG_VHOST, stats_json: F.STATS_VHOST });
  await openConsole(page, "pagespeed_admin", "#/statistics");
  await expect(page.getByTestId("page-updated")).toBeVisible();
});

test("the shared page header carries the title, scope, and refresh controls", async ({ page }) => {
  await mockAdmin(page, "pagespeed_admin", F.allReplies());
  await openConsole(page, "pagespeed_admin", "#/statistics");
  await expect(page.getByRole("heading", { level: 1, name: "Statistics" })).toBeVisible();
  const toggle = page.getByRole("button", { name: "Auto-refresh · 5 s" });
  await expect(toggle).toHaveAttribute("aria-pressed", "true");
  await expect(page.getByRole("button", { name: "Refresh", exact: true })).toBeVisible();
  const stamp = page.getByText(/^updated /);
  await expect(stamp).toBeVisible();
  await expect(stamp).toHaveAttribute("title", /^\d{4}-\d{2}-\d{2}T/);
  await toggle.click();
  await expect(toggle).toHaveAttribute("aria-pressed", "false");
  await expect(page.getByText(/^paused · updated /)).toBeVisible();
});

test("the page uses the shared full-bleed width", async ({ page }) => {
  await mockAdmin(page, "pagespeed_admin", F.allReplies());
  await openConsole(page, "pagespeed_admin", "#/statistics");
  await expect(page.locator("main .page")).toHaveCSS("max-width", "none");
});

test("counters group into named, collapsible families", async ({ page }) => {
  await mockAdmin(page, "pagespeed_admin", F.allReplies());
  await openConsole(page, "pagespeed_admin", "#/statistics");
  const groups = page.locator(".stat-group");
  await expect(groups).toHaveCount(6);
  // Families by what they count, in the family table's order, not by the
  // first word of a name: num_flushes is page rewriting, the
  // num_resource_fetch counters are origin fetches.
  await expect(groups.locator("summary")).toContainText([
    "Page rewriting", "Optimizer serving", "Origin fetches", "Images", "CSS", "JavaScript",
  ]);
  const optimizer = groups.filter({ hasText: "Optimizer serving" });
  await expect(optimizer.locator("tbody tr")).toHaveCount(2);
  // The count is announced as a count, not as part of the family's name.
  await expect(optimizer.locator("summary")).toHaveAccessibleName("Optimizer serving, 2 counters");
  await optimizer.locator("summary").click();
  await expect(optimizer.locator("tbody tr").first()).toBeHidden();
});

test("the delta column is opt-in and shows movement since the page opened", async ({ page }) => {
  const firstVars = (F.STATS_VHOST.body as { variables: Record<string, number> }).variables;
  const secondReply = {
    status: 200,
    body: {
      variables: {
        ...firstVars,
        num_flushes: firstVars.num_flushes + 25,
        ipro_daemon_served: Math.max(0, firstVars.ipro_daemon_served - 3),
      },
      maxlength: 60,
    },
  };
  await mockAdmin(page, "pagespeed_admin", {
    ...F.allReplies(),
    stats_json: (call) => (call === 0 ? F.STATS_VHOST : secondReply),
  });
  await openConsole(page, "pagespeed_admin", "#/statistics");
  await expect(page.getByRole("columnheader", { name: "Change since opened" })).toHaveCount(0);
  await page.getByRole("checkbox", { name: "Change since opened" }).check();
  await expect(page.getByRole("columnheader", { name: "Change since opened" }).first()).toBeVisible();
  await page.getByRole("button", { name: "Refresh", exact: true }).click();
  const rewriting = page.locator(".stat-group", { hasText: "Page rewriting" });
  await expect(rewriting.locator("tr", { hasText: "num_flushes" })).toContainText("+25");
  const optimizer = page.locator(".stat-group", { hasText: "Optimizer serving" });
  await expect(optimizer.locator("tr", { hasText: "ipro_daemon_served" })).toContainText("-3");
  await expect(page.locator(".delta-pos").first()).toBeVisible();
  await expect(page.locator(".delta-neg").first()).toBeVisible();
});

test("descriptions render in their own column after the value, only while the toggle is on", async ({ page }) => {
  await mockAdmin(page, "pagespeed_admin", F.allReplies());
  await openConsole(page, "pagespeed_admin", "#/statistics");
  await expect(page.locator("tr", { hasText: "num_flushes" }).locator("td.stat-desc")).toBeVisible();
  await page.getByRole("checkbox", { name: "Show descriptions" }).uncheck();
  await expect(page.locator(".stat-desc")).toHaveCount(0);
  await expect(page.getByRole("columnheader", { name: "Description" })).toHaveCount(0);
});

test("the old Console page lands on Statistics with the Δ column on", async ({ page }) => {
  await mockAdmin(page, "pagespeed_admin", F.allReplies());
  await openConsole(page, "pagespeed_admin", "#/console");
  await expect(page).toHaveURL(/#\/statistics\?delta=1$/);
  await expect(page.getByRole("heading", { level: 1, name: "Statistics" })).toBeVisible();
  await expect(page.getByRole("checkbox", { name: "Change since opened" })).toBeChecked();
  await expect(page.getByRole("button", { name: "Change since opened" }).first()).toBeVisible();
});

test("a long counter list starts collapsed except page rewriting; a search opens the matches", async ({ page }) => {
  const variables: Record<string, number> = { num_flushes: 3 };
  for (let i = 0; i < 70; i++) variables[`css_counter_${i}`] = i;
  variables.javascript_blocks = 1;
  await mockAdmin(page, "pagespeed_admin", {
    ...F.allReplies(),
    stats_json: F.ok({ variables, maxlength: 60 }),
  });
  await openConsole(page, "pagespeed_admin", "#/statistics");
  const css = page.locator(".stat-group", { hasText: "CSS" });
  const rewriting = page.locator(".stat-group", { hasText: "Page rewriting" });
  await expect(rewriting).toHaveJSProperty("open", true);
  await expect(css).toHaveJSProperty("open", false);
  await css.locator("summary").click();
  await expect(css).toHaveJSProperty("open", true);
  await css.locator("summary").click();
  await expect(css).toHaveJSProperty("open", false);
  await page.getByRole("searchbox", { name: "Search counters" }).fill("javascript");
  await expect(page.locator(".stat-group", { hasText: "JavaScript" })).toHaveJSProperty("open", true);
});

test("a new search opens a group the reader had closed", async ({ page }) => {
  const variables: Record<string, number> = { num_flushes: 3, javascript_blocks: 1 };
  for (let i = 0; i < 70; i++) variables[`css_counter_${i}`] = i;
  await mockAdmin(page, "pagespeed_admin", { ...F.allReplies(), stats_json: F.ok({ variables, maxlength: 60 }) });
  await openConsole(page, "pagespeed_admin", "#/statistics");
  const rewriting = page.locator(".stat-group", { hasText: "Page rewriting" });
  await rewriting.locator("summary").click();
  await expect(rewriting).toHaveJSProperty("open", false);
  await page.getByRole("searchbox", { name: "Search counters" }).fill("flushes");
  await expect(rewriting).toHaveJSProperty("open", true);
});

test("a per-host console marks the shared cache families as whole-server, and says why the shared-memory one reads zero", async ({ page }) => {
  const stats = F.STATS_VHOST.body as { variables: Record<string, number> };
  await mockAdmin(page, "pagespeed_admin", {
    ...F.allReplies(),
    stats_json: {
      status: 200,
      body: { ...stats, variables: { ...stats.variables, cyclone_cache_hits: 8_000, file_cache_hits: 200, shm_cache_hits: 0, shm_cache_misses: 0, num_flushes: 22 } },
    },
  });
  await openConsole(page, "pagespeed_admin", "#/statistics");
  await page.getByLabel("Search counters").fill("cache_");
  await expect(page.getByTestId("stat-group-whole-server-cyclone")).toContainText("not this host's alone");
  await expect(page.getByTestId("stat-group-whole-server-file")).toContainText("not this host's alone");
  await expect(page.getByTestId("stat-group-whole-server-shm")).toContainText("shows zeros here");
  await expect(page.locator("summary", { hasText: "Cyclone cache" }).getByTestId("scope-chip-server")).toBeVisible();
  // The chip is said too: the summary's name, and the table region is described by the note.
  await expect(page.locator("summary", { hasText: "Cyclone cache" })).toHaveAttribute("aria-label", /, whole server$/);
  await expect(page.getByRole("region", { name: "Cyclone cache statistics" })).toHaveAttribute("aria-describedby", "stat-group-note-cyclone");
});

test("a counter the answer marks as the whole server's says so in its row, on a host's console only", async ({ page }) => {
  const stats = F.STATS_VHOST.body as { variables: Record<string, number> };
  const body = { ...stats, variables: { ...stats.variables, file_cache_hits: 200, num_flushes: 22, memcache_async: 1 }, server_wide: ["file_cache_hits", "num_flushes"] };
  await mockAdmin(page, "pagespeed_admin", { ...F.allReplies(), config: F.CONFIG_VHOST, stats_json: F.ok(body) });
  await openConsole(page, "pagespeed_admin", "#/statistics");
  await page.getByLabel("Search counters").fill("num_flushes");
  const row = page.getByRole("row", { name: /num_flushes/ });
  await expect(row.getByTestId("scope-chip-server")).toBeVisible();
  // Its family says it for the shared caches: not again in each row.
  await page.getByLabel("Search counters").fill("file_cache_hits");
  await expect(page.getByRole("row", { name: /file_cache_hits/ })).toBeVisible();
  await expect(page.getByRole("row", { name: /file_cache_hits/ }).getByTestId("scope-chip-server")).toHaveCount(0);
  await mockAdmin(page, "pagespeed_global_admin", { ...F.allReplies(), config: F.CONFIG_GLOBAL, stats_json: F.ok({ ...body, scope: "global" }) });
  await openConsole(page, "pagespeed_global_admin", "#/statistics");
  await expect(page.getByTestId("statistics-scope")).toHaveText("Whole-server statistics");
  await page.getByLabel("Search counters").fill("num_flushes");
  await expect(row).toBeVisible();
  await expect(row.getByTestId("scope-chip-server")).toHaveCount(0);
});

test("the whole-server console shows no whole-server notes on its cache families", async ({ page }) => {
  await mockAdmin(page, "pagespeed_global_admin", { config: F.CONFIG_GLOBAL, stats_json: F.STATS_GLOBAL });
  await openConsole(page, "pagespeed_global_admin", "#/statistics");
  await page.getByLabel("Search counters").fill("cache_");
  await expect(page.locator("[data-testid^=stat-group-whole-server-]")).toHaveCount(0);
});

test("counters read Name | Value | Description, and zero values can be hidden", async ({ page }) => {
  await mockAdmin(page, "pagespeed_admin", F.allReplies());
  await openConsole(page, "pagespeed_admin", "#/statistics");
  const table = page.locator("table.stat-table").first();
  await expect(table.getByRole("columnheader")).toHaveText([/Name/, /Value/, "Description"]);
  const rows = page.locator("table.stat-table tbody tr");
  const before = await rows.count();
  await page.getByTestId("statistics-hide-zero").check();
  await expect.poll(() => rows.count()).toBeLessThan(before);
  for (const cell of await page.locator("table.stat-table .value-cell").allTextContents()) expect(cell.trim()).not.toBe("0");
  // Graphs is a sidebar entry of its own: no second set of tabs between the two pages.
  await expect(page.getByRole("navigation", { name: "Statistics views" })).toHaveCount(0);
});

test("counters this release never records sit in one closed group at the end", async ({ page }) => {
  await mockAdmin(page, "pagespeed_admin", {
    config: F.CONFIG_VHOST,
    stats_json: {
      status: 200,
      body: {
        variables: { num_flushes: 4, csp_blocked_rewrites: 0, "html-worker-queue-depth": 0, "rewrite-worker-queue-depth": 0, "low-priority-worked-queue-depth": 0 },
        timestamp_ms: 1_790_000_000_000,
      },
    },
  });
  await openConsole(page, "pagespeed_admin", "#/statistics");
  const groups = page.locator("details.stat-group");
  await expect(groups.last().locator("summary")).toHaveText(/^Not recorded in this release\s*3$/);
  await expect(groups.last()).not.toHaveAttribute("open", "");
  await expect(groups.first()).toHaveAttribute("open", "");
  // They do not count toward the page's counters.
  await expect(page.getByTestId("statistics-count")).toHaveText("2 of 2 counters");
  // A search that finds them opens the group.
  const search = page.getByRole("searchbox", { name: "Search counters" });
  await search.fill("worker-queue");
  await expect(groups.last()).toHaveAttribute("open", "");
  await expect(groups.last().locator("tr", { hasText: "rewrite-worker-queue-depth" })).toBeVisible();
  await search.fill("");
  await expect(groups.last()).not.toHaveAttribute("open", "");
  await groups.last().locator("summary").click();
  await expect(groups.last().locator("tr", { hasText: "html-worker-queue-depth" }).locator("td.stat-desc")).toHaveText(
    "Not recorded in this release. Always 0.",
  );
  await expect(page.locator("tr", { hasText: "csp_blocked_rewrites" }).locator("td.stat-desc")).toContainText(
    "so 0 does not mean the policy blocks nothing.",
  );
});

test("a cache family links to the Cache page's Storage view", async ({ page }) => {
  const stats = F.STATS_GLOBAL.body as { variables: Record<string, number> };
  await mockAdmin(page, "pagespeed_global_admin", {
    ...F.allReplies(),
    config: F.CONFIG_GLOBAL,
    stats_json: { status: 200, body: { ...stats, variables: { ...stats.variables, cyclone_cache_hits: 8_000, num_flushes: 22 } } },
  });
  await openConsole(page, "pagespeed_global_admin", "#/statistics");
  await page.getByLabel("Search counters").fill("cache_");
  const note = page.getByTestId("stat-group-storage-cyclone");
  await expect(note).toBeVisible();
  const link = note.getByRole("link", { name: "Storage, on the Cache page" });
  await expect(link).toHaveAttribute("href", "#/caches?view=storage");
  await link.click();
  await expect(page.getByTestId("cache-storage")).toBeVisible();
  // A family that is not a cache has no such link.
  await page.goBack();
  await page.getByLabel("Search counters").fill("num_flushes");
  await expect(page.locator("details.stat-group").first()).toBeVisible();
  await expect(page.locator("[data-testid^=stat-group-storage-]")).toHaveCount(0);
});

test("a counter that holds a moment shows a date and time, the raw value on hover", async ({ page }) => {
  const at = Date.UTC(2026, 11, 20, 7, 10, 47);
  const vars = (F.STATS_VHOST.body as { variables: Record<string, number> }).variables;
  await mockAdmin(page, "pagespeed_admin", {
    ...F.allReplies(),
    stats_json: F.ok({ ...(F.STATS_VHOST.body as object), variables: { ...vars, process_start_ms: at } }),
  });
  await openConsole(page, "pagespeed_admin", "#/statistics");
  await page.getByRole("searchbox", { name: "Search counters" }).fill("process_start_ms");
  const row = page.locator("table.stat-table tbody tr").filter({ hasText: "process_start_ms" });
  await expect(row.locator(".value-cell").first()).toHaveText("2026-12-20 07:10:47");
  await expect(row.locator(".value-cell").first()).toHaveAttribute("title", `UTC+00:00; 2026-12-20T07:10:47.000Z (${at})`);
});

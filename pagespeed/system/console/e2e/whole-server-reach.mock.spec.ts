// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.

import { expect, test, type Page } from "@playwright/test";
import * as F from "./support/fixtures";
import { mockAdmin, openConsole, ORIGIN } from "./support/mock-admin";

/** The web server refuses visitors the whole-server console: every path under it answers 403. */
async function closeWholeServer(page: Page): Promise<{ probes: () => number }> {
  let probes = 0;
  await page.route(`${ORIGIN}/pagespeed_global_admin/**`, (route) => {
    if (new URL(route.request().url()).pathname === "/pagespeed_global_admin/config") probes++;
    return route.fulfill({ status: 403, contentType: "text/html", body: "Forbidden" });
  });
  return { probes: () => probes };
}

const ready = (page: Page) => expect(page.locator("main")).toBeVisible();

test("a closed whole-server console: no link to it on Overview, Savings, Logs or URL detail; one probe for the tab", async ({ page }) => {
  await mockAdmin(page, "pagespeed_admin", { ...F.allReplies(), message_history: F.MESSAGES, cache: F.cacheWithLookup() });
  const closed = await closeWholeServer(page);
  const requests: string[] = [];
  page.on("request", (r) => {
    if (r.url().includes("/pagespeed_global_admin/")) requests.push(`${r.method()} ${new URL(r.url()).pathname}`);
  });

  await openConsole(page, "pagespeed_admin", "#/overview");
  await ready(page);
  await expect(page.getByTestId("optimizer-scope-note")).toContainText("whole-server console");
  await expect(page.getByTestId("optimizer-scope-note").locator("a")).toHaveCount(0);

  // The scope chip names the host and leads nowhere.
  await expect(page.getByTestId("console-scope")).toContainText("Scope:");
  await expect(page.locator("a[data-testid=console-scope]")).toHaveCount(0);

  await page.evaluate(() => (window.location.hash = "#/savings"));
  await expect(page.getByTestId("optimizer-scope-note")).toContainText("whole-server console");
  await expect(page.getByTestId("optimizer-scope-note").locator("a")).toHaveCount(0);

  await page.evaluate(() => (window.location.hash = "#/logs?level=error"));
  await expect(page.getByTestId("logs-per-vhost")).toBeVisible();
  await expect(page.getByRole("link", { name: "whole-server console", exact: true })).toHaveCount(0);

  await page.evaluate(() => (window.location.hash = "#/urls/detail?url=%2Fa.css&host=www.example.test&scheme=https"));
  await expect(page.getByTestId("url-detail-per-vhost")).toBeVisible();
  await expect(page.getByRole("link", { name: "whole-server console", exact: true })).toHaveCount(0);

  // One HEAD for the whole tab, across every page.
  expect(closed.probes()).toBe(1);
  expect(requests).toEqual(["HEAD /pagespeed_global_admin/config"]);
});

test("an open (or unknown) whole-server console keeps the link", async ({ page }) => {
  await mockAdmin(page, "pagespeed_admin", F.allReplies());
  await openConsole(page, "pagespeed_admin", "#/overview");
  await ready(page);
  await expect(page.getByTestId("optimizer-scope-note").locator("a")).toHaveAttribute("href", /pagespeed_global_admin\/#\/savings$/);
});

test("a per-host console's scope chip opens the whole-server console", async ({ page }) => {
  await mockAdmin(page, "pagespeed_admin", F.allReplies());
  await openConsole(page, "pagespeed_admin", "#/overview");
  await ready(page);
  // Its name says where it leads, not only its title (a hover): the visible host, then the destination.
  const chip = page.getByRole("link", { name: /^Scope: \S+ — open the whole-server console$/ });
  await expect(chip).toHaveAttribute("href", /\/pagespeed_global_admin\/$/);
  await expect(chip).toHaveAttribute("title", /\nOpen the whole-server console$/);
  await expect(chip).toHaveCSS("text-decoration-line", "underline");
  // A target at least 24 px tall.
  expect((await chip.boundingBox())!.height).toBeGreaterThanOrEqual(24);
  // On a narrow phone the chip gives way to the head of the drawer, which leads to the same place.
  await page.setViewportSize({ width: 390, height: 800 });
  await page.getByRole("button", { name: "Toggle menu" }).click();
  const drawerChip = page.locator("a.drawer-chip");
  await expect(drawerChip).toHaveAttribute("href", /\/pagespeed_global_admin\/$/);
  await expect(page.getByRole("link", { name: /^\S+ — open the whole-server console$/ })).toHaveAttribute("href", /\/pagespeed_global_admin\/$/);
  expect((await drawerChip.boundingBox())!.height).toBeGreaterThanOrEqual(24);
});

test("the whole-server console's scope chip is not a link", async ({ page }) => {
  await mockAdmin(page, "pagespeed_global_admin", { ...F.allReplies(), config: F.CONFIG_GLOBAL, stats_json: F.STATS_GLOBAL });
  await openConsole(page, "pagespeed_global_admin", "#/overview");
  await ready(page);
  await expect(page.getByTestId("console-scope")).toHaveText("Scope: Whole server. The figures cover every site this web server serves.");
  await expect(page.locator("a[data-testid=console-scope]")).toHaveCount(0);
});

test("Cache, Storage marks the Cyclone rows its Scope line says are per process", async ({ page }) => {
  const backend = [
    "Cyclone cache '/cache/cyclone.dat' statistics:",
    "Scope: hit, read and eviction counts are for this server process since it started; entries, size and write buffer wraps are for the whole cache file",
    "Current entries: 64740",
    "RAM cache bytes: 0",
    "RAM cache hits: 0",
    "Reads served (RAM + disk): 275",
    "Evictions: 0",
  ].join("\n");
  await mockAdmin(page, "pagespeed_admin", {
    ...F.allReplies(),
    cache: { status: 200, body: { ...(F.CACHE_STRUCTURE.body as Record<string, unknown>), backend_stats: backend } },
  });
  await openConsole(page, "pagespeed_admin", "#/caches?view=storage");
  // The raw counters are folded away under Storage; open them.
  await page.getByTestId("cache-raw-counters").locator("summary").click();
  const grid = page.locator(".stats-grid");
  await expect(grid).toContainText("Reads served (RAM + disk) (this process)");
  await expect(grid).toContainText("RAM cache hits (this process)");
  await expect(grid).toContainText("Evictions (this process)");
  await expect(grid.getByText("Current entries", { exact: true })).toBeVisible();
  await expect(grid.getByText("RAM cache bytes", { exact: true })).toBeVisible();
});

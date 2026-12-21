// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.

// The optimizer daemon's pages: serve savings as the module records them,
// readable health checks, explained back-pressure counters. Self-contained
// (support/mock-admin.ts); run after build.sh.

import { expect, test } from "@playwright/test";
import * as F from "./support/fixtures";
import { mockAdmin, openConsole } from "./support/mock-admin";

test.use({ locale: "en-US", timezoneId: "UTC" });

test.describe("Daemon panels", () => {
  test("serve savings: recorded by the module, per class, with unserved classes named instead of zero rows", async ({ page }) => {
    // A module that reports an HTML cache: the note points to its page.
    await mockAdmin(page, "pagespeed_admin", {
      config: F.CONFIG_VHOST,
      stats_json: F.ok({ variables: { daemon_html_evaluated: 1 }, timestamp_ms: 1_790_000_000_000 }),
      "v1/daemon/stats": F.DAEMON_STATS,
    });
    await openConsole(page, "pagespeed_admin", "#/daemon/cache");
    await expect(page.getByTestId("serve-savings-source")).toContainText("The optimizer's own tally. The module adds to it");
    const table = page.getByTestId("serve-savings-table");
    // By accessible name: below 375 px a row header also carries its original size, hidden here.
    await expect(table.getByRole("rowheader")).toHaveCount(3);
    for (const [i, name] of ["Images", "CSS", "Total"].entries()) await expect(table.getByRole("rowheader").nth(i)).toHaveAccessibleName(name);
    await expect(page.getByTestId("serve-savings-table-image")).toContainText("648 KB");
    await expect(page.getByTestId("serve-savings-table-image")).toContainText("72%");
    const notServed = page.getByTestId("serve-savings-not-served");
    await expect(notServed).toHaveText(
      "No optimized copies served from the optimizer's cache so far for: HTML, JavaScript. Stored HTML pages are counted on the HTML cache page.",
    );
    await expect(notServed.getByRole("link", { name: "HTML cache page" })).toHaveAttribute("href", "#/html-cache");
    // The raw counters sit behind a collapsed disclosure, out of the default view.
    const raw = page.getByTestId("serve-savings-raw");
    await expect(raw).toBeVisible();
    await expect(raw).not.toHaveAttribute("open", "");
    await raw.getByText("Raw counters").click();
    await expect(raw.getByText(/css\.hits/)).toBeVisible();
  });

  test("serve savings: on a phone the open raw counters stay inside the page", async ({ page }) => {
    await page.setViewportSize({ width: 390, height: 800 });
    await mockAdmin(page, "pagespeed_admin", {
      config: F.CONFIG_VHOST,
      stats_json: F.ok({ variables: { daemon_html_evaluated: 1 }, timestamp_ms: 1_790_000_000_000 }),
      "v1/daemon/stats": F.DAEMON_STATS,
    });
    await openConsole(page, "pagespeed_admin", "#/daemon/cache");
    const raw = page.getByTestId("serve-savings-raw");
    await raw.getByText("Raw counters").click();
    await expect(raw.getByText(/css\.hits/)).toBeVisible();
    const overflow = await page.evaluate(() => document.documentElement.scrollWidth - document.documentElement.clientWidth);
    expect(overflow).toBeLessThanOrEqual(0);
    // The value column sits inside the card.
    const card = await raw.boundingBox();
    const value = await raw.locator("td.num").first().boundingBox();
    expect(value!.x + value!.width).toBeLessThanOrEqual(card!.x + card!.width + 1);
  });

  test("serve savings: a server that reports no HTML cache gets no pointer to its page", async ({ page }) => {
    // Module statistics without a single daemon_html_* counter.
    await mockAdmin(page, "pagespeed_admin", {
      config: F.CONFIG_VHOST,
      stats_json: F.ok({ variables: { resource_fetches: 1 }, timestamp_ms: 1_790_000_000_000 }),
      "v1/daemon/stats": F.DAEMON_STATS,
    });
    await openConsole(page, "pagespeed_admin", "#/daemon/cache");
    await expect(page.getByTestId("serve-savings-not-served")).toHaveText(
      "No optimized copies served from the optimizer's cache so far for: HTML, JavaScript.",
    );
    await expect(page.getByTestId("serve-savings-not-served").getByRole("link")).toHaveCount(0);
  });

  test("serve savings: nothing served yet", async ({ page }) => {
    await mockAdmin(page, "pagespeed_admin", { config: F.CONFIG_VHOST, "v1/daemon/stats": F.DAEMON_STATS_EMPTY });
    await openConsole(page, "pagespeed_admin", "#/daemon/cache");
    await expect(page.getByTestId("serve-savings-none")).toBeVisible();
    await expect(page.getByTestId("serve-savings-table")).toHaveCount(0);
    await expect(page.getByTestId("serve-savings-not-served")).toContainText("CSS, Images");
  });

  test("serve savings: an optimizer that reports none", async ({ page }) => {
    await mockAdmin(page, "pagespeed_admin", {
      config: F.CONFIG_VHOST,
      "v1/daemon/stats": { status: 200, body: { cache: { entries: 3, size_bytes: 1024 } } },
    });
    await openConsole(page, "pagespeed_admin", "#/daemon/cache");
    await expect(page.getByTestId("serve-savings-absent")).toBeVisible();
  });

  test("serve savings: the optimizer unreachable keeps the existing empty state", async ({ page }) => {
    await mockAdmin(page, "pagespeed_admin", { config: F.CONFIG_VHOST, "v1/daemon/stats": F.UNREACHABLE });
    await openConsole(page, "pagespeed_admin", "#/daemon/cache");
    await expect(page.getByTestId("daemon-unreachable")).toBeVisible();
  });

  test("serve savings end in a total row", async ({ page }) => {
    await mockAdmin(page, "pagespeed_admin", {
      config: F.CONFIG_VHOST,
      "v1/daemon/health": F.HEALTH_OK,
      "v1/daemon/stats": F.DAEMON_STATS,
    });
    await openConsole(page, "pagespeed_admin", "#/daemon/cache");
    const total = page.getByTestId("serve-savings-table-total");
    await expect(total).toContainText("21.4 MB");
    await expect(total).toContainText("20.7 MB");
    await expect(total).toContainText("673 KB");
    await expect(total).toContainText("3%");
  });

  test("a stats endpoint the optimizer is too old for reads as unsupported", async ({ page }) => {
    await mockAdmin(page, "pagespeed_admin", {
      config: F.CONFIG_VHOST,
      "v1/daemon/health": F.HEALTH_BELOW_FLOOR,
      "v1/daemon/stats": F.UNSUPPORTED,
    });
    await openConsole(page, "pagespeed_admin", "#/daemon/cache");
    await expect(page.getByTestId("statistics-unavailable")).toBeVisible();
    await expect(page.getByTestId("serve-savings-raw")).toHaveCount(0);
  });

  test("the global console shows the same daemon savings", async ({ page }) => {
    await mockAdmin(page, "pagespeed_global_admin", {
      config: F.CONFIG_GLOBAL,
      "v1/daemon/health": F.HEALTH_OK,
      "v1/daemon/stats": F.DAEMON_STATS,
    });
    await openConsole(page, "pagespeed_global_admin", "#/daemon/cache");
    await expect(page.getByTestId("serve-savings-table-total")).toContainText("673 KB");
  });

  test("health checks read as pass or fail, not as JSON", async ({ page }) => {
    await mockAdmin(page, "pagespeed_admin", { config: F.CONFIG_VHOST, "v1/daemon/health": F.HEALTH_CHECK_FAILING });
    await openConsole(page, "pagespeed_admin", "#/daemon/status");
    // Plain names; the optimizer's own id stays one hover away.
    await expect(page.getByRole("row", { name: /Cache directory configured/ })).toContainText("Pass");
    const failing = page.getByRole("row", { name: /Cache open/ });
    await expect(failing).toContainText("Fail");
    await expect(failing.getByRole("rowheader")).toHaveAttribute("title", "cache_open");
    await expect(page.getByText('{"pass"')).toHaveCount(0);
  });

  test("the health facts are a table, and the status word reads in sentence case", async ({ page }) => {
    await mockAdmin(page, "pagespeed_admin", {
      config: F.CONFIG_VHOST,
      "v1/daemon/health": F.HEALTH_OK,
      "v1/daemon/stats": F.DAEMON_STATS,
    });
    await openConsole(page, "pagespeed_admin", "#/daemon/status");
    await expect(page.getByTestId("optimizer-facts").getByRole("row", { name: /Uptime/ })).toBeVisible();
    // The status is a sentence-case phrase, shown as written.
    const status = page.getByTestId("tile-optimizer-health-value");
    await expect(status).toHaveText("Healthy, ready");
    await expect(status).toHaveCSS("text-transform", "none");
  });

  test("back-pressure explains the skipped notifications", async ({ page }) => {
    await mockAdmin(page, "pagespeed_admin", {
      config: F.CONFIG_VHOST,
      "v1/daemon/stats": F.DAEMON_STATS,
      "v1/daemon/cooldowns": { status: 200, body: { cooldowns: [] } },
    });
    await openConsole(page, "pagespeed_admin", "#/daemon/back-pressure");
    await expect(page.getByText("Already handled is not an error.")).toBeVisible();
  });
});

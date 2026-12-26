// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.

// Which scope the console says it shows. Self-contained
// (support/mock-admin.ts); run after build.sh.

import { expect, test } from "@playwright/test";
import * as F from "./support/fixtures";
import { mockAdmin, openConsole } from "./support/mock-admin";

test.use({ locale: "en-US", timezoneId: "UTC" });

const daemon = { "v1/daemon/health": F.HEALTH_OK, "v1/daemon/stats": F.DAEMON_STATS };

test.describe("Console scope", () => {
  test("a nameless configured host falls back to the request host", async ({ page }) => {
    await mockAdmin(page, "pagespeed_admin", { config: F.CONFIG_VHOST_NAMELESS, stats_json: F.STATS_VHOST, ...daemon });
    await openConsole(page, "pagespeed_admin");
    await expect(page.getByTestId("overview-scope")).toContainText("This host (console.test)");
    await expect(page.getByTestId("overview-scope")).not.toContainText(":0");
    await openConsole(page, "pagespeed_admin", "#/statistics");
    await expect(page.getByText("Statistics of this host (console.test)")).toBeVisible();
    await openConsole(page, "pagespeed_admin", "#/configuration");
    await expect(page.getByText("Configuration of this host (console.test)")).toBeVisible();
  });

  test("a renamed global admin path is labelled by the configuration", async ({ page }) => {
    await mockAdmin(page, "renamed_admin", { config: F.CONFIG_GLOBAL, stats_json: F.STATS_GLOBAL, ...daemon });
    await openConsole(page, "renamed_admin", "#/statistics");
    await expect(page.getByText("Whole-server statistics")).toBeVisible();
    await expect(page.getByTestId("console-scope")).toHaveText("Scope: Whole server. The figures cover every site this web server serves.");
  });

  test("the configuration is read once for the whole console", async ({ page }) => {
    const mock = await mockAdmin(page, "pagespeed_admin", {
      config: F.CONFIG_VHOST,
      stats_json: F.STATS_VHOST,
      message_history: { status: 200, body: { scope: "process", next: 0, messages: [] } },
      ...daemon,
    });
    await openConsole(page, "pagespeed_admin");
    await expect(page.getByTestId("module-card")).toBeVisible();
    await page.locator(".nav-item", { hasText: "Statistics" }).click();
    await page.locator(".nav-item", { hasText: "Logs" }).click();
    await expect(page.getByRole("heading", { level: 1, name: "Logs" })).toBeVisible();
    expect(mock.calls("config")).toBe(1);
  });
});

test.describe("Scope chips and the console label", () => {
  const wholeServer = () => ({ ...F.allReplies(), config: F.CONFIG_GLOBAL, stats_json: F.STATS_GLOBAL, "v1/daemon/stats": F.OPT_STATS_PAGE });
  const perHost = () => ({ ...F.allReplies(), "v1/daemon/stats": F.OPT_STATS_PAGE });

  test("the whole-server console without a lens shows no scope chips; the cards still name their scope", async ({ page }) => {
    await mockAdmin(page, "pagespeed_global_admin", wholeServer());
    await openConsole(page, "pagespeed_global_admin", "#/overview");
    await expect(page.getByTestId("module-card")).toBeVisible();
    await expect(page.locator("main .scope-chip")).toHaveCount(0);
    await expect(page.getByTestId("module-card")).toHaveAccessibleName(/whole server/);
    await expect(page.getByTestId("optimizer-card")).toHaveAccessibleName(/whole server/);
    await openConsole(page, "pagespeed_global_admin", "#/savings");
    await page.getByTestId("savings-counted").locator("summary").click();
    await expect(page.getByTestId("savings-module-card")).toBeVisible();
    await expect(page.locator("main .scope-chip")).toHaveCount(0);
    await expect(page.getByTestId("savings-module-card")).toHaveAccessibleName(/whole server/);
    await expect(page.getByTestId("savings-optimizer-card")).toHaveAccessibleName(/whole server/);
  });

  test("under a host lens, the cards that do not follow it say whole server", async ({ page }) => {
    // Past the warm-up, so the card of what holds savings back is shown.
    const { variables } = F.STATS_GLOBAL.body as { variables: Record<string, number> };
    const stats_json = () => F.ok({ variables: { ...variables, process_start_ms: Date.now() - 26 * 3_600_000 }, timestamp_ms: Date.now() });
    await mockAdmin(page, "pagespeed_global_admin", { ...wholeServer(), stats_json });
    await openConsole(page, "pagespeed_global_admin", "#/overview?lens=www.example.com");
    await expect(page.getByTestId("module-card").locator(".scope-chip")).toHaveText("whole server");
    await expect(page.getByTestId("optimizer-card").locator(".scope-chip")).toHaveText("whole server");
    // A heading with a chip reads as its title and, in brackets, its scope.
    await expect(page.locator("#module-heading")).toHaveAccessibleName(/^By type \( ?whole server ?\)$/);
    await openConsole(page, "pagespeed_global_admin", "#/savings?lens=www.example.com");
    await expect(page.getByTestId("savings-lens-host")).toBeVisible();
    await expect(page.getByTestId("savings-module-card").locator(".scope-chip")).toHaveText("whole server");
    await expect(page.locator("#savings-optimizer-heading .scope-chip")).toHaveText("whole server");
    await expect(page.getByTestId("savings-lens-host").locator(".scope-chip")).toHaveText("this host");
    await expect(page.locator("#savings-holding-back-heading .scope-chip")).toHaveText("whole server");
  });

  test("a per-host console marks only the whole-server cards", async ({ page }) => {
    await mockAdmin(page, "pagespeed_admin", perHost());
    await openConsole(page, "pagespeed_admin", "#/overview");
    await expect(page.getByTestId("module-card")).toBeVisible();
    await expect(page.getByTestId("module-card").locator(".scope-chip")).toHaveCount(0);
    await expect(page.getByTestId("module-card")).toHaveAccessibleName(/this host/);
    await expect(page.getByTestId("optimizer-card").locator(".scope-chip")).toHaveText("whole server");
    await openConsole(page, "pagespeed_admin", "#/savings");
    await page.getByTestId("savings-counted").locator("summary").click();
    await expect(page.getByTestId("savings-module-card")).toBeVisible();
    await expect(page.getByTestId("savings-module-card").locator(".scope-chip")).toHaveCount(0);
    await expect(page.getByTestId("savings-module-card")).toHaveAccessibleName(/this host/);
    await expect(page.locator("#savings-optimizer-heading .scope-chip")).toHaveText("whole server");
  });

  for (const on of [true, false]) {
    test(`a per-host console with per-host statistics ${on ? "on" : "off"} ${on ? "names its host only" : "says its figures cover the whole server"}`, async ({ page }) => {
      const config = F.ok({ ...(F.CONFIG_VHOST.body as Record<string, unknown>), per_host_statistics: on });
      await mockAdmin(page, "pagespeed_admin", { ...perHost(), config });
      const off = "Per-host statistics are off, so these figures cover the whole server.";
      const lines: Array<[string, string, string]> = [
        ["#/overview", "overview-scope", "This host (www.example.test:80)"],
        ["#/savings", "savings-scope", "This host (www.example.test:80)"],
      ];
      for (const [hash, id, line] of lines) {
        await openConsole(page, "pagespeed_admin", hash);
        await expect(page.getByTestId(id)).toHaveText(on ? line : `${line}. ${off}`);
      }
      await openConsole(page, "pagespeed_admin", "#/statistics");
      const statistics = page.getByText(/^Statistics of this host/);
      await expect(statistics).toHaveText(on ? "Statistics of this host (www.example.test:80)" : `Statistics of this host (www.example.test:80). ${off}`);
      await expect(page.getByText(off)).toHaveCount(on ? 0 : 1);

      // The module's cards say whose counts they are, and so does a URL's page.
      const stats_json = () => {
        const s = F.STATS_VHOST.body as { variables: Record<string, number> };
        return F.ok({ ...s, variables: { ...s.variables, process_start_ms: Date.now() - 26 * 3_600_000, css_filter_parse_failures: 4 }, timestamp_ms: Date.now() });
      };
      await mockAdmin(page, "pagespeed_admin", { ...perHost(), config, stats_json });
      await openConsole(page, "pagespeed_admin", "#/overview");
      await expect(page.locator("#module-heading .scope-chip")).toHaveText(on ? [] : ["whole server"]);
      await openConsole(page, "pagespeed_admin", "#/savings");
      await expect(page.getByTestId("reason-css-parse")).toBeVisible();
      await expect(page.locator("#savings-holding-back-heading .scope-chip")).toHaveText(on ? [] : ["whole server"]);
      await openConsole(page, "pagespeed_admin", "#/urls/detail?scheme=https&host=www.example.test&url=%2Fhero.png");
      await expect(page.getByTestId("url-counters-note")).toHaveText(
        `These are ${on ? "this host's counts" : "whole-server counts"}, not a verdict on this URL.`,
      );
    });
  }

  test("the whole-server console never says per-host statistics are off", async ({ page }) => {
    const config = F.ok({ ...(F.CONFIG_GLOBAL.body as Record<string, unknown>), per_host_statistics: false });
    await mockAdmin(page, "pagespeed_global_admin", { ...wholeServer(), config });
    await openConsole(page, "pagespeed_global_admin", "#/overview");
    await expect(page.getByTestId("overview-scope")).toHaveText("Whole server (all hosts)");
    await expect(page.getByText(/Per-host statistics are off/)).toHaveCount(0);
  });

  test("a per-host console names its host in the top bar", async ({ page }) => {
    await mockAdmin(page, "pagespeed_admin", perHost());
    await openConsole(page, "pagespeed_admin", "#/overview");
    await expect(page.getByTestId("module-card")).toBeVisible();
    await expect(page.getByTestId("console-scope")).toHaveText(/^Scope: \S+ — open the whole-server console$/);
    await expect(page.getByTestId("console-scope")).not.toContainText("Whole server");
    await expect(page.locator(".topbar")).not.toContainText("Admin");
  });

  test("the whole-server console is labelled as such, also under a host filter", async ({ page }) => {
    await mockAdmin(page, "pagespeed_global_admin", wholeServer());
    await openConsole(page, "pagespeed_global_admin", "#/overview");
    await expect(page.getByTestId("console-scope")).toHaveText("Scope: Whole server. The figures cover every site this web server serves.");
    await openConsole(page, "pagespeed_global_admin", "#/savings?lens=www.example.com");
    await expect(page.getByTestId("console-scope")).toHaveText("Scope: Whole server. The figures cover every site this web server serves.");
  });

  test("the scope's meaning is in the chip's text, not only in its title", async ({ page }) => {
    await mockAdmin(page, "pagespeed_global_admin", wholeServer());
    await openConsole(page, "pagespeed_global_admin", "#/overview");
    const chip = page.getByTestId("console-scope");
    // Seen: the name only; read: the name and what it means.
    await expect(chip).toHaveText("Scope: Whole server. The figures cover every site this web server serves.");
    await expect(chip.locator(".visually-hidden").last()).toHaveText(". The figures cover every site this web server serves.");
    await expect(chip).toHaveAttribute("title", "Whole server: The figures cover every site this web server serves.");
  });

  for (const width of [1440, 768, 390, 320]) {
    test(`the scope chip is in the bar at ${width} px, or at the head of the drawer`, async ({ page }) => {
      await page.setViewportSize({ width, height: 800 });
      await mockAdmin(page, "pagespeed_global_admin", wholeServer());
      await openConsole(page, "pagespeed_global_admin", "#/overview");
      await expect(page.getByTestId("module-card")).toBeVisible();
      const chip = page.getByTestId("console-scope");
      if (width > 430) {
        await expect(chip).toBeVisible();
        expect(await chip.evaluate((el) => el.scrollWidth <= el.clientWidth)).toBe(true);
      } else {
        await expect(chip).toBeHidden();
        await page.getByRole("button", { name: "Toggle menu" }).click();
        await expect(page.locator(".drawer-chip")).toHaveText("Whole server");
        // No pointer to rest on the chip: the scope's meaning is said under it.
        await expect(page.getByTestId("drawer-scope-note")).toHaveText("The figures cover every site this web server serves.");
        await expect(page.getByTestId("drawer-scope-note")).toBeVisible();
      }
    });
  }
});

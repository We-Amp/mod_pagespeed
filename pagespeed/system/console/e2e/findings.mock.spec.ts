// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.

// The overview's findings: what needs attention, worst first, each with the
// fix, a documentation link and an acknowledge control. Self-contained
// (support/mock-admin.ts); run after build.sh.

import { expect, test, type Page } from "@playwright/test";
import * as F from "./support/fixtures";
import {
  mockAdmin,
  openConsole,
  type Leaf,
  type MockOptions,
  type Reply,
  type Responder,
} from "./support/mock-admin";

test.use({ locale: "en-US", timezoneId: "UTC" });

const PHONE = { width: 390, height: 844 } as const;
const ADMIN = "pagespeed_global_admin" as const;

function replies(extra: Partial<Record<Leaf, Responder>> = {}): Partial<Record<Leaf, Responder>> {
  return {
    stats_json: F.STATS_GLOBAL,
    config: F.CONFIG_GLOBAL,
    "v1/daemon/health": F.HEALTH_OK,
    "v1/daemon/stats": F.DAEMON_STATS,
    message_history: F.messageGroups([]),
    ...extra,
  };
}

async function open(page: Page, extra: Partial<Record<Leaf, Responder>> = {}, options: MockOptions = {}) {
  const mock = await mockAdmin(page, ADMIN, replies(extra), options);
  const errors: string[] = [];
  page.on("pageerror", (e) => errors.push(e.message));
  await openConsole(page, ADMIN);
  await expect(page.getByTestId("module-card")).toBeVisible();
  return { mock, errors };
}

const aclRow = (): F.GroupRowFixture => ({ level: "warning", template: F.ACL_TEMPLATE, count: 1, last_ms: Date.now() - 60_000 });
// Recent: the refusal a serving process repeats at start-up (warning level),
// one minute ago. Finding (i) reads only a recent refusal.
const volumeRow = (): F.GroupRowFixture => ({
  level: "warning",
  template: F.VOLUME_TEMPLATE,
  count: 1,
  recent: 1,
  last_ms: Date.now() - 60_000,
});

const withBody = (reply: Reply, patch: Record<string, unknown>): Reply => ({
  ...reply,
  body: { ...(reply.body as Record<string, unknown>), ...patch },
});

test.describe("Overview findings", () => {
  test("the admin-exposure warning in the log is a finding with its fix and documentation", async ({ page }) => {
    const { errors } = await open(page, { message_history: F.messageGroups([aclRow()]) });
    const finding = page.getByTestId("alert-admin-exposed");
    await expect(finding).toContainText("requested from an address other than this server itself");
    await expect(finding.getByTestId("finding-fix")).toHaveText(
      "Fix: Restrict the admin paths to trusted addresses at the web server, or acknowledge this if the console is " +
        "public on purpose.",
    );
    await expect(finding.getByTestId("snippet-code")).toContainText("Require local");
    await expect(finding.locator(".level-badge-warning")).toHaveText(/warning/i);
    await expect(finding.getByRole("link", { name: "Documentation" })).toHaveAttribute(
      "href",
      "https://modpagespeed.com/docs/admin-console/#access-control",
    );
    await expect(finding.getByRole("link", { name: "Documentation" })).toHaveAttribute("rel", "noopener noreferrer");
    await expect(finding.getByRole("link", { name: "Details" })).toHaveAttribute("href", "#/logs?source=module&level=warning");
    await expect(page.getByTestId("findings-summary")).toHaveText("1 finding needs action");
    expect(errors).toEqual([]);
  });

  test("the optimizer's cache not in use is an error and ranks first", async ({ page }) => {
    await open(page, { message_history: F.messageGroups([aclRow(), volumeRow()]) });
    const findings = page.getByTestId("alerts").locator('[data-testid^="alert-"]');
    // The recent refusal is this finding's evidence, not a warning listed a second time.
    await expect(findings).toHaveCount(2);
    await expect(findings.first()).toHaveAttribute("data-testid", "alert-volume-not-opened");
    await expect(findings.first().locator(".level-badge-error")).toBeVisible();
    await expect(findings.first().getByTestId("finding-fix")).toHaveText(
      "Fix: Install module and optimizer packages from the same release, then restart the web server and the optimizer.",
    );
    // The sentence, the fix and the folded log line name one cause: the packages.
    await expect(findings.first()).not.toContainText("DaemonVolumePath");
    // So no path is offered to paste; the access finding below it has its snippet.
    await expect(findings.first().getByTestId("snippet")).toHaveCount(0);
    await expect(findings.nth(1).getByTestId("snippet")).toBeVisible();
    await expect(page.getByTestId("findings-summary")).toHaveText("2 findings need action");
  });

  test("one cause is one finding, and the log's own line is folded behind the written sentence", async ({ page }) => {
    const now = Date.now();
    await open(page, {
      message_history: F.messageGroups([
        { level: "warning", template: F.ACL_TEMPLATE, count: 6, recent: 4, last_ms: now - 30_000 },
        volumeRow(),
        { level: "warning", template: "Slow origin response for URL", count: 5, recent: 3, last_ms: now - 60_000 },
      ]),
    });
    const all = page.getByTestId("alerts");
    // Two findings need action; the warnings in the log are a note, listed apart.
    await expect(all.locator('[data-testid^="alert-"]')).toHaveCount(2);
    await expect(page.getByTestId("notes-list").locator('[data-testid^="alert-"]')).toHaveCount(1);
    // Each cause once: the admin warning and the refusal are not repeated under "Warnings in the log".
    const warnings = page.getByTestId("alert-recent-warnings");
    await expect(warnings).toContainText("3 warnings in the last 15 minutes, of 1 kind, besides those with a finding of their own.");
    await expect(warnings.getByTestId("finding-details").locator("li")).toHaveText(["×3 Slow origin response for URL"]);
    await expect(page.getByTestId("findings-summary")).toHaveText("2 findings need action · 1 note · 3 warnings in the last 15 min");
    const count = (text: string, needle: string) => text.split(needle).length - 1;
    const folded = await all.evaluate((el) => {
      const clone = el.cloneNode(true) as HTMLElement;
      clone.querySelectorAll("details").forEach((d) => d.remove());
      return { outside: clone.textContent ?? "", everything: el.textContent ?? "" };
    });
    expect(count(folded.everything, "admin handler")).toBe(0);
    expect(count(folded.everything, "in-place optimization is OFF")).toBe(1);
    // No log template in the open: a sentence states the cause.
    expect(folded.outside).not.toContain("in-place optimization is OFF");
    expect(folded.outside).not.toContain("Slow origin response");
    const cache = page.getByTestId("alert-volume-not-opened");
    await expect(cache.locator(".alert-message")).toHaveText(
      "The web server is not using the optimizer's cache: the module logged that the module and optimizer " +
        "packages use different cache layouts, so it opened nothing.",
    );
    // The line itself is one activation away, by pointer or keyboard.
    const line = cache.getByTestId("finding-details").locator("li");
    await expect(line).toBeHidden();
    await cache.locator("summary").focus();
    await page.keyboard.press("Enter");
    await expect(line).toBeVisible();
    await expect(line).toHaveText(F.VOLUME_TEMPLATE);
  });

  test("an old refusal or the start-up race in the log is not the cache finding", async ({ page }) => {
    await open(page, {
      message_history: F.messageGroups([
        { level: "error", template: F.VOLUME_TEMPLATE, count: 1, recent: 0, last_ms: Date.now() - 3_600_000 },
        {
          level: "warning",
          template:
            "nothing will be recorded for in-place optimization: cannot open the optimizer worker's cache volume at " +
            "/var/cache/pagespeed-optimizer/vN: permission denied (attempt N of N)",
          count: 1,
          recent: 1,
          last_ms: Date.now() - 30_000,
        },
      ]),
    });
    await expect(page.getByTestId("alert-recent-warnings")).toHaveCount(1);
    await expect(page.getByTestId("alert-volume-not-opened")).toHaveCount(0);
    await expect(page.getByTestId("findings-summary")).toHaveText("Nothing needs action · 1 note · 1 warning in the last 15 min");
  });

  test("a log that cannot be read is never \"Nothing needs action\"", async ({ page }) => {
    await open(page, { message_history: { status: 500, body: { success: false, error: "internal" } } });
    await expect(page.getByTestId("findings-summary")).toHaveText("Findings unavailable: the module log could not be read");
    // The strip's colour is the verdict's; the findings clause says in words that it has no findings to show.
    await expect(page.getByTestId("health-summary")).toContainText(/^Working\. .*Findings unavailable: the module log could not be read\.$/);
    await expect(page.getByTestId("findings-mark")).toHaveCount(0);
    await expect(page.getByTestId("alerts")).toHaveCount(0);
  });

  test("acknowledge moves a finding to the acknowledged group, and Restore brings it back", async ({ page }) => {
    await open(page, { message_history: F.messageGroups([aclRow()]) });
    await page.getByRole("button", { name: "Acknowledge Admin console reachable from the network" }).click();
    await expect(page.getByTestId("alert-admin-exposed")).toHaveCount(0);
    await expect(page.getByTestId("findings-summary")).toHaveText("Nothing needs action · 1 acknowledged");
    const group = page.getByTestId("findings-acknowledged");
    await expect(group).toBeVisible();
    await group.locator("summary").click();
    await expect(page.getByTestId("acknowledged-admin-exposed")).toContainText("Admin console reachable from the network");
    await page.getByRole("button", { name: "Restore Admin console reachable from the network" }).click();
    await expect(page.getByTestId("alert-admin-exposed")).toBeVisible();
    await expect(group).toHaveCount(0);
  });

  test("an acknowledgement survives a reload", async ({ page }) => {
    await open(page, { message_history: F.messageGroups([aclRow()]) });
    await page.getByRole("button", { name: "Acknowledge Admin console reachable from the network" }).click();
    await page.reload();
    await expect(page.getByTestId("module-card")).toBeVisible();
    await expect(page.getByTestId("findings-acknowledged")).toBeVisible();
    await expect(page.getByTestId("alert-admin-exposed")).toHaveCount(0);
  });

  test("a cleared finding forgets its acknowledgement and comes back armed", async ({ page }) => {
    test.setTimeout(45_000);
    // Grouped reads 0-1: the warning is in the log; 2: it has rotated out; 3 and later: logged again.
    const { mock } = await open(page, {
      message_history: F.messageGroups((n) => (n === 2 ? [] : [aclRow()])),
    });
    await page.getByRole("button", { name: "Acknowledge Admin console reachable from the network" }).click();
    await expect(page.getByTestId("alert-admin-exposed")).toHaveCount(0);
    await expect.poll(() => mock.calls("message_history"), { timeout: 25_000 }).toBeGreaterThanOrEqual(4);
    await expect(page.getByTestId("alert-admin-exposed")).toBeVisible({ timeout: 6_000 });
  });

  test("warnings in the last 15 minutes are one finding with the count and a link to warnings", async ({ page }) => {
    const now = Date.now();
    await open(page, {
      message_history: F.messageGroups([
        { level: "warning", template: "Slow origin response for URL", count: 30, recent: 12, last_ms: now - 60_000 },
        { level: "error", template: "Fetch of URL failed", count: 3, recent: 2, last_ms: now - 120_000 },
        { level: "info", template: "CycloneCache enabled at /var/cache/mod_pagespeed/", count: 1, recent: 1, last_ms: now },
      ]),
    });
    const finding = page.getByTestId("alert-recent-warnings");
    await expect(finding).toContainText("14 warnings and errors in the last 15 minutes, of 2 kinds.");
    await expect(finding.getByTestId("finding-details").locator("li")).toHaveText([
      "×12 Slow origin response for URL",
      "×2 Fetch of URL failed",
    ]);
    await expect(page.getByTestId("findings-summary")).toHaveText("Nothing needs action · 1 note · 14 warnings and errors in the last 15 min");
    // A note: in the closed Notes list, under the findings.
    await expect(finding).toBeHidden();
    await page.getByTestId("notes-list").locator(":scope > summary").click();
    await expect(finding.getByTestId("finding-fix")).toHaveText("Note: See Logs, grouped by kind. Kinds that need action get their own finding.");
    await finding.getByRole("link", { name: "Details" }).click();
    await expect(page).toHaveURL(/#\/logs\?source=module&level=warning$/);
  });

  test("a finding's details render log text as text", async ({ page }) => {
    const dialogs: string[] = [];
    page.on("dialog", (d) => {
      dialogs.push(d.message());
      void d.dismiss();
    });
    await open(page, {
      message_history: F.messageGroups([
        { level: "warning", template: "<img src=x onerror=alert(N)> javascript:alert(N)", count: 1, recent: 1, last_ms: Date.now() },
      ]),
    });
    const finding = page.getByTestId("alert-recent-warnings");
    await expect(finding.getByTestId("finding-details")).toContainText("<img src=x onerror=alert(N)> javascript:alert(N)");
    await expect(finding.locator("img")).toHaveCount(0);
    await expect(finding.locator("a[href^='javascript']")).toHaveCount(0);
    expect(dialogs).toEqual([]);
  });

  test("an older module without grouped answers still raises the log findings", async ({ page }) => {
    await open(page, {
      message_history: F.plainMessages([
        { severity: "warning", message: F.ACL_LINE },
        { severity: "warning", message: F.recentLine(60_000, "Warning", "Slow origin response for https://www.example.test/b.js") },
      ]),
    });
    await expect(page.getByTestId("alert-admin-exposed")).toBeVisible();
    await expect(page.getByTestId("alert-recent-warnings")).toContainText(
      "1 warning in the last 15 minutes, of 1 kind.",
    );
    await expect(page.getByTestId("findings-summary")).toHaveText(
      "1 finding needs action · 1 note · 1 warning in the last 15 min",
    );
  });

  test("an acknowledged warnings finding still has its count on the summary line", async ({ page }) => {
    const now = Date.now();
    await open(page, {
      message_history: F.messageGroups([
        { level: "warning", template: "Slow origin response for URL", count: 30, recent: 15, last_ms: now - 60_000 },
      ]),
    });
    await expect(page.getByTestId("findings-summary")).toHaveText("Nothing needs action · 1 note · 15 warnings in the last 15 min");
    await page.getByTestId("notes-list").locator(":scope > summary").click();
    await page.getByRole("button", { name: "Acknowledge Warnings in the log" }).click();
    await expect(page.getByTestId("findings-summary")).toHaveText(
      "Nothing needs action · 15 warnings in the last 15 min · 1 acknowledged",
    );
  });

  test("no findings: one calm line with the counters' time base", async ({ page }) => {
    const vars = (F.STATS_GLOBAL.body as { variables: Record<string, number> }).variables;
    await open(page, {
      stats_json: () => withBody(F.STATS_GLOBAL, { variables: { ...vars, process_start_ms: Date.now() - 3 * 3_600_000 } }),
      "v1/daemon/stats": () => withBody(F.DAEMON_STATS, { started_at_ms: Date.now() - 2 * 3_600_000 }),
    });
    await expect(page.getByTestId("findings-summary")).toHaveText("Nothing needs action");
    // Each source's time base is stated once, in its tile, in the sentence's words.
    await expect(page.getByTestId("since-module")).toHaveText("since the web server started 3 h ago");
    await expect(page.getByTestId("since-optimizer")).toHaveText("since the optimizer started 2 h ago");
    await expect(page.getByTestId("since-module")).toHaveCount(1);
    await expect(page.getByTestId("since-optimizer")).toHaveCount(1);
    await expect(page.getByTestId("health-summary")).toContainText("since the optimizer started 2 h ago");
    await expect(page.getByTestId("alerts")).toHaveCount(0);
  });

  test("the optimizer's failure on the first load is remembered after it answers again", async ({ page }) => {
    const firstDown = (ok: Responder): Responder => (call, request) =>
      call === 0 ? F.UNREACHABLE : typeof ok === "function" ? ok(call, request) : ok;
    await open(page, {
      "v1/daemon/health": firstDown(F.HEALTH_OK),
      "v1/daemon/stats": firstDown(F.DAEMON_STATS),
    });
    await expect(page.getByTestId("alert-daemon-unreachable")).toBeVisible();
    const recovered = page.getByTestId("alert-daemon-recovered");
    await expect(recovered).toContainText("did not answer at", { timeout: 12_000 });
    await expect(page.getByTestId("alert-daemon-unreachable")).toHaveCount(0);
    await expect(page.getByTestId("findings-summary")).toHaveText("Nothing needs action · 1 note");
  });

  test("a recently started optimizer is an info finding, not an action", async ({ page }) => {
    await open(page, { "v1/daemon/stats": () => withBody(F.DAEMON_STATS, { started_at_ms: Date.now() - 120_000 }) });
    const finding = page.getByTestId("alert-optimizer-restarted");
    await expect(finding).toContainText("The optimizer started 2 min ago");
    await expect(page.getByTestId("findings-summary")).toHaveText("Nothing needs action · 1 note");
    await expect(page.getByTestId("notes-list").locator(":scope > summary")).toHaveText("Notes (1)");
    await page.getByTestId("notes-list").locator(":scope > summary").click();
    await expect(finding.locator(".level-badge-info")).toHaveText("Note");
    await expect(finding.getByTestId("finding-fix")).toHaveText(
      "Note: Expected after an update or a planned restart. If it restarts on its own, the optimizer log says why.",
    );
    await expect(page.getByTestId("alerts")).toHaveCount(0);
  });

  test("the public-by-configuration note waits while the public intro says the same", async ({ page }) => {
    const text = "Options\n  PublicAdminAccess (paa)   True\n";
    await open(page, {
      config: { status: 200, body: { config: text, effective_config: text, scope: "global", host: "" } },
      message_history: F.messageGroups([
        {
          level: "info",
          template: "mod_pagespeed: This console is public by configuration (PublicAdminAccess on).",
          count: 1,
          last_ms: Date.now() - 60_000,
        },
      ]),
    });
    await expect(page.getByTestId("public-intro")).toBeVisible();
    await expect(page.getByTestId("findings-summary")).toHaveText("Nothing needs action");
    await expect(page.getByTestId("alert-admin-public")).toHaveCount(0);
    await page.getByTestId("public-intro-hide").click();
    await expect(page.getByTestId("findings-summary")).toHaveText("Nothing needs action · 1 note");
    await page.getByTestId("notes-list").locator(":scope > summary").click();
    const note = page.getByTestId("alert-admin-public");
    await expect(note).toContainText("PublicAdminAccess is on, so anyone who can reach this address can open the console.");
    // "Nothing to do if that is intended." stands alone, without a label.
    await expect(note.getByTestId("finding-fix")).toHaveText("Nothing to do if that is intended.");
  });

  test("one log read per sample", async ({ page }) => {
    const { mock } = await open(page);
    await page.waitForTimeout(11_000);
    const n = mock.calls("stats_json");
    expect(n).toBeGreaterThanOrEqual(2);
    expect(Math.abs(mock.calls("message_history") - n)).toBeLessThanOrEqual(1);
  });

  test("phone: findings stack without sideways scrolling", async ({ page }) => {
    await page.setViewportSize(PHONE);
    await open(page, { message_history: F.messageGroups([aclRow(), volumeRow()]) });
    await expect(page.getByTestId("alert-volume-not-opened")).toBeVisible();
    await expect(page.getByRole("button", { name: "Acknowledge Optimizer's cache not in use" })).toBeVisible();
    expect(
      await page.evaluate(() => document.scrollingElement!.scrollWidth <= document.scrollingElement!.clientWidth + 1),
    ).toBe(true);
  });
});

// A fix that names a setting comes with the setting to paste, in the web
// server's own syntax.
test.describe("Overview findings: a setting to paste", () => {
  const access = () => ({ message_history: F.messageGroups([aclRow()]) });
  const APACHE =
    "<Location /pagespeed_admin>\n    Require local\n</Location>\n" +
    "<Location /pagespeed_global_admin>\n    Require local\n</Location>";
  const NGINX =
    "location = /pagespeed_admin { allow 127.0.0.1; allow ::1; deny all; }\n" +
    "location ^~ /pagespeed_admin/ { allow 127.0.0.1; allow ::1; deny all; }\n" +
    "location = /pagespeed_global_admin { allow 127.0.0.1; allow ::1; deny all; }\n" +
    "location ^~ /pagespeed_global_admin/ { allow 127.0.0.1; allow ::1; deny all; }";
  const IIS = "pagespeed InfoUrlsLocalOnly on";
  const APACHE_VOLUME = "ModPagespeedDaemonVolumePath /var/cache/pagespeed-optimizer/v3/cache";
  const NGINX_VOLUME = "pagespeed DaemonVolumePath /var/cache/pagespeed-optimizer/v3/cache;";

  /**
   * The access finding and the cache finding in its path form (found from
   * the counters: 60 requests fell through in 15 minutes, none served), which
   * offers Apache and nginx only. The page clock is driven by hand.
   */
  async function openBoth(page: Page, options: MockOptions = {}) {
    const start = Date.parse("2026-09-26T10:00:00Z");
    await page.clock.install({ time: start });
    const stats: Responder = (call) => ({
      status: 200,
      body: {
        variables: {
          ...(F.STATS_GLOBAL.body as { variables: Record<string, number> }).variables,
          process_start_ms: start - 3_600_000,
          ipro_daemon_served: 100,
          ipro_daemon_fallthrough_css: 10 + call,
          ipro_daemon_fallthrough_js: 10,
          ipro_daemon_fallthrough_image: 10,
        },
      },
    });
    const health = withBody(F.HEALTH_OK, { uptime_seconds: 3_600 });
    const daemonStats = withBody(F.DAEMON_STATS, { started_at_ms: start - 3_600_000 });
    await mockAdmin(
      page,
      ADMIN,
      replies({ stats_json: stats, "v1/daemon/health": health, "v1/daemon/stats": daemonStats, ...access() }),
      options,
    );
    await openConsole(page, ADMIN);
    await expect(page.getByTestId("module-card")).toBeVisible();
    for (let i = 0; i < 190 && !(await page.getByTestId("alert-volume-not-opened").isVisible()); i++) {
      await page.clock.runFor(5_000);
    }
    await expect(page.getByTestId("alert-volume-not-opened").getByTestId("snippet")).toBeVisible();
  }

  /** The clipboard a secure page has; what it was handed is read back with copied(). */
  async function grantClipboard(page: Page) {
    await page.addInitScript(() => {
      Object.defineProperty(navigator, "clipboard", {
        configurable: true,
        value: {
          writeText: async (text: string) => {
            (window as unknown as { __copied: string }).__copied = text;
          },
        },
      });
    });
  }
  const copied = (page: Page) => page.evaluate(() => (window as unknown as { __copied?: string }).__copied);

  test("no Server header and nothing remembered: the first tab, one tab per server", async ({ page }) => {
    const { errors } = await open(page, access());
    const finding = page.getByTestId("alert-admin-exposed");
    await expect(finding.getByRole("tab")).toHaveText(["Apache", "nginx", "IIS"]);
    await expect(finding.getByRole("tab", { name: "Apache" })).toHaveAttribute("aria-selected", "true");
    await expect(finding.getByTestId("snippet-code")).toHaveText(APACHE);
    await expect(page.getByTestId("snippet-detected")).toHaveCount(0);
    // The panel is named by its selected tab.
    await expect(finding.getByRole("tabpanel", { name: "Apache" })).toBeVisible();
    // The findings list is a polite live region; a snippet inside it is not read out when a tab changes.
    await expect(finding.getByTestId("snippet")).toHaveAttribute("aria-live", "off");
    expect(
      await finding.getByTestId("snippet-code").evaluate((el) => el.closest("[aria-live]")?.getAttribute("aria-live")),
    ).toBe("off");
    expect(errors).toEqual([]);
  });

  test("the optimizer not answering names a directive to check, with nothing to paste", async ({ page }) => {
    await open(page, { "v1/daemon/health": F.UNREACHABLE, "v1/daemon/stats": F.UNREACHABLE, ...access() });
    const finding = page.getByTestId("alert-daemon-unreachable");
    await expect(finding.getByTestId("finding-fix")).toContainText("DaemonApiSocketPath");
    await expect(finding.getByTestId("snippet")).toHaveCount(0);
    await expect(page.getByTestId("snippet")).toHaveCount(1);
  });

  test("tabs by mouse and by keyboard", async ({ page }) => {
    await open(page, access());
    const finding = page.getByTestId("alert-admin-exposed");
    await finding.getByRole("tab", { name: "nginx" }).click();
    await expect(finding.getByTestId("snippet-code")).toHaveText(NGINX);
    // Arrow keys move and select, and focus follows; only the selected tab is a tab stop.
    await finding.getByRole("tab", { name: "nginx" }).focus();
    await page.keyboard.press("ArrowRight");
    await expect(finding.getByRole("tab", { name: "IIS" })).toBeFocused();
    await expect(finding.getByTestId("snippet-code")).toHaveText(IIS);
    await expect(finding.locator('[role="tab"][tabindex="0"]')).toHaveText("IIS");
    await page.keyboard.press("ArrowRight");
    await expect(finding.getByTestId("snippet-code")).toHaveText(APACHE);
  });

  test("a tab chosen in one finding moves every snippet that has that server", async ({ page }) => {
    await openBoth(page);
    const volume = page.getByTestId("alert-volume-not-opened");
    const finding = page.getByTestId("alert-admin-exposed");
    await expect(volume.getByTestId("finding-fix")).toHaveText(
      "Fix: Point the web server's DaemonVolumePath at the optimizer's cache directory (--cache-dir) followed by /cache.",
    );
    await expect(volume.getByRole("tab")).toHaveText(["Apache", "nginx"]);
    await expect(volume.getByTestId("snippet-code")).toHaveText(APACHE_VOLUME);
    await volume.getByRole("tab", { name: "nginx" }).click();
    await expect(volume.getByTestId("snippet-code")).toHaveText(NGINX_VOLUME);
    await expect(finding.getByRole("tab", { name: "nginx" })).toHaveAttribute("aria-selected", "true");
    await expect(finding.getByTestId("snippet-code")).toHaveText(NGINX);
    // A server the other finding does not have: that one falls back to its first tab.
    await finding.getByRole("tab", { name: "IIS" }).click();
    await expect(finding.getByTestId("snippet-code")).toHaveText(IIS);
    await expect(volume.getByRole("tab", { name: "Apache" })).toHaveAttribute("aria-selected", "true");
    // The tab and its focus survive the refreshes that follow.
    await finding.getByRole("tab", { name: "IIS" }).focus();
    await page.clock.runFor(10_000);
    await expect(finding.getByRole("tab", { name: "IIS" })).toBeFocused();
    await expect(finding.getByTestId("snippet-code")).toHaveText(IIS);
  });

  test("the Server header preselects its server and says where the choice came from", async ({ page }) => {
    await open(page, access(), { server: "nginx/1.26.2" });
    const finding = page.getByTestId("alert-admin-exposed");
    await expect(finding.getByRole("tab", { name: "nginx" })).toHaveAttribute("aria-selected", "true");
    await expect(finding.getByTestId("snippet-detected")).toHaveText("From the Server header: nginx");
    await expect(finding.getByTestId("snippet-code")).toHaveText(NGINX);
    // The header is a hint: another tab can still be chosen, and the hint stays in view.
    await finding.getByRole("tab", { name: "Apache" }).click();
    await expect(finding.getByTestId("snippet-code")).toHaveText(APACHE);
    await expect(finding.getByTestId("snippet-detected")).toHaveText("From the Server header: nginx");
  });

  test("a header that names a proxy, not one of the three servers, preselects nothing", async ({ page }) => {
    await open(page, access(), { server: "envoy" });
    const finding = page.getByTestId("alert-admin-exposed");
    await expect(finding.getByRole("tab", { name: "Apache" })).toHaveAttribute("aria-selected", "true");
    await expect(finding.getByTestId("snippet-detected")).toHaveCount(0);
  });

  test("per finding: a detected server it lacks yields to the remembered one it has", async ({ page }) => {
    await page.addInitScript(() => localStorage.setItem("pagespeed.snippet.dialect", "nginx"));
    await openBoth(page, { server: "Microsoft-IIS/10.0" });
    const finding = page.getByTestId("alert-admin-exposed");
    await expect(finding.getByRole("tab", { name: "IIS" })).toHaveAttribute("aria-selected", "true");
    await expect(finding.getByTestId("snippet-detected")).toHaveText("From the Server header: IIS");
    const volume = page.getByTestId("alert-volume-not-opened");
    await expect(volume.getByRole("tab", { name: "nginx" })).toHaveAttribute("aria-selected", "true");
    await expect(volume.getByTestId("snippet-code")).toHaveText(NGINX_VOLUME);
    await expect(volume.getByTestId("snippet-detected")).toHaveCount(0);
  });

  test("the chosen tab is remembered across a reload", async ({ page }) => {
    await open(page, access());
    await page.getByTestId("alert-admin-exposed").getByRole("tab", { name: "IIS" }).click();
    expect(await page.evaluate(() => localStorage.getItem("pagespeed.snippet.dialect"))).toBe("iis");
    await page.reload();
    await expect(page.getByTestId("alert-admin-exposed").getByRole("tab", { name: "IIS" })).toHaveAttribute(
      "aria-selected",
      "true",
    );
    await expect(page.getByTestId("snippet-detected")).toHaveCount(0);
  });

  test("a remembered tab yields to the server the header names", async ({ page }) => {
    await page.addInitScript(() => localStorage.setItem("pagespeed.snippet.dialect", "iis"));
    await open(page, access(), { server: "Apache/2.4.62 (Debian)" });
    await expect(page.getByTestId("alert-admin-exposed").getByRole("tab", { name: "Apache" })).toHaveAttribute(
      "aria-selected",
      "true",
    );
  });

  test("storage that refuses: the tabs still work for this page view", async ({ page }) => {
    await page.addInitScript(() => {
      const refuse = () => {
        throw new DOMException("blocked", "SecurityError");
      };
      Storage.prototype.getItem = refuse;
      Storage.prototype.setItem = refuse;
    });
    const { errors } = await open(page, access());
    const finding = page.getByTestId("alert-admin-exposed");
    await expect(finding.getByTestId("snippet-code")).toHaveText(APACHE);
    await finding.getByRole("tab", { name: "nginx" }).click();
    await expect(finding.getByTestId("snippet-code")).toHaveText(NGINX);
    expect(errors).toEqual([]);
  });

  test("Copy on a finding hands over its title, message, fix, version and time; the panel links to diagnostics", async ({ page }) => {
    await grantClipboard(page);
    await open(page, access());
    const finding = page.getByTestId("alert-admin-exposed");
    // Named apart from the snippet's own Copy in the same finding.
    await expect(finding.getByTestId("finding-copy-admin-exposed")).toHaveText("Copy finding");
    await expect(finding.getByRole("button", { name: "Copy", exact: true })).toHaveCount(1);
    await finding.getByTestId("finding-copy-admin-exposed").click();
    await expect(finding.getByTestId("finding-copy-admin-exposed-status")).toHaveText("Copied");
    const text = (await copied(page)) ?? "";
    const label = (await finding.locator(".finding-label").textContent()) ?? "";
    expect(text.split("\n")[0]).toBe(label.trim());
    // The message and the fix as the page shows them.
    const message = ((await finding.locator(".alert-message").first().textContent()) ?? "").trim();
    const fix = ((await finding.getByTestId("finding-fix").first().textContent()) ?? "").replace(/^\s*Fix:\s*/, "").trim();
    expect(text.split("\n")[1]).toBe(message);
    expect(text).toContain(`\nFix: ${fix}\n`);
    expect(text).toMatch(/\nConsole: \S+\nTime: \d{4}-\d{2}-\d{2}T/);
    await expect(page.getByTestId("findings-diagnostics")).toHaveAttribute("href", "#/support");
  });

  test("Copy hands the selected snippet to the clipboard and says Copied in a status region", async ({ page }) => {
    await grantClipboard(page);
    const { errors } = await open(page, access());
    const finding = page.getByTestId("alert-admin-exposed");
    const status = finding.getByTestId("snippet-status");
    await expect(status).toHaveAttribute("role", "status");
    await expect(status).toHaveText("");
    await finding.getByRole("tab", { name: "nginx" }).click();
    await finding.getByTestId("snippet").getByRole("button", { name: "Copy" }).click();
    await expect(status).toHaveText("Copied");
    // Exactly the lines shown, line breaks included.
    expect(await copied(page)).toBe(NGINX);
    expect(await copied(page)).toBe(await finding.getByTestId("snippet-code").textContent());
    // Choosing another tab clears the word.
    await finding.getByRole("tab", { name: "Apache" }).click();
    await expect(status).toHaveText("");
    expect(errors).toEqual([]);
  });

  test("a console over plain HTTP has no clipboard: Copy still copies through the selection", async ({ page }) => {
    await page.addInitScript(() => {
      Object.defineProperty(navigator, "clipboard", { configurable: true, value: undefined });
      document.execCommand = ((command: string) => {
        (window as unknown as { __copied: string }).__copied = `${command}:${String(getSelection())}`;
        return true;
      }) as typeof document.execCommand;
    });
    const { errors } = await open(page, access());
    const finding = page.getByTestId("alert-admin-exposed");
    await finding.getByRole("tab", { name: "IIS" }).click();
    await finding.getByTestId("snippet-copy").click();
    await expect(finding.getByTestId("snippet-status")).toHaveText("Copied");
    expect(await copied(page)).toBe(`copy:${IIS}`);
    expect(await page.evaluate(() => String(getSelection()))).toBe("");
    expect(errors).toEqual([]);
  });

  test("the browser refuses to copy: the snippet is selected, and the status says to copy it by hand", async ({ page }) => {
    await page.addInitScript(() => {
      Object.defineProperty(navigator, "clipboard", {
        configurable: true,
        value: { writeText: async () => Promise.reject(new Error("denied")) },
      });
      document.execCommand = (() => false) as typeof document.execCommand;
    });
    const { errors } = await open(page, access());
    const finding = page.getByTestId("alert-admin-exposed");
    await finding.getByRole("tab", { name: "IIS" }).click();
    await finding.getByTestId("snippet-copy").click();
    await expect(finding.getByTestId("snippet-status")).toHaveText("Selected: copy it with the keyboard");
    expect(await page.evaluate(() => String(getSelection()))).toBe(IIS);
    expect(errors).toEqual([]);
  });

  test("phone: a snippet wraps inside its finding, with no sideways scrolling", async ({ page }) => {
    await page.setViewportSize(PHONE);
    await open(page, access(), { server: "nginx" });
    const code = page.getByTestId("alert-admin-exposed").getByTestId("snippet-code");
    await expect(code).toBeVisible();
    expect(await code.evaluate((el) => el.scrollWidth <= el.clientWidth + 1)).toBe(true);
    expect(
      await page.evaluate(() => document.scrollingElement!.scrollWidth <= document.scrollingElement!.clientWidth + 1),
    ).toBe(true);
  });
});

test.describe("Findings on every page", () => {
  const START = Date.parse("2026-09-26T10:00:00Z");
  const PUBLIC = "Options\n  PublicAdminAccess (paa)   True\n";
  const health = withBody(F.HEALTH_OK, { uptime_seconds: 7_200 });
  const daemonStats = withBody(F.DAEMON_STATS, { started_at_ms: START - 7_200_000 });
  /** In-place counters that fall through and never serve; `step` per read. */
  const falling = (step: number): Responder => (call) => ({
    status: 200,
    body: {
      variables: {
        ...(F.STATS_GLOBAL.body as { variables: Record<string, number> }).variables,
        process_start_ms: START - 7_200_000,
        ipro_daemon_served: 100,
        ipro_daemon_fallthrough_css: 10 + step * call,
        ipro_daemon_fallthrough_js: 10,
        ipro_daemon_fallthrough_image: 10,
      },
    },
  });

  test("an active finding is counted beside Overview on every page, in words for a screen reader", async ({ page }) => {
    await open(page, { message_history: F.messageGroups([aclRow()]) });
    const count = page.getByTestId("nav-findings-count");
    await expect(count).toHaveText("1");
    await expect(page.getByRole("navigation").getByRole("link", { name: /^Overview\b.*1 finding needs action$/ })).toBeVisible();
    await page.goto(`${page.url().split("#")[0]}#/logs`);
    await expect(page.getByRole("heading", { level: 1 })).toBeVisible();
    await expect(count).toHaveText("1");
  });

  test("navigation keeps the 15-minute history: the Overview does not start over", async ({ page }) => {
    await page.clock.install({ time: START });
    await mockAdmin(page, ADMIN, replies({ stats_json: falling(1), "v1/daemon/health": health, "v1/daemon/stats": daemonStats }));
    await openConsole(page, ADMIN);
    await expect(page.getByTestId("module-card")).toBeVisible();
    // Ten minutes on the Overview, then six on Logs (the shell reads every 30 s there).
    for (let i = 0; i < 120; i++) await page.clock.runFor(5_000);
    await page.evaluate(() => (window.location.hash = "#/logs"));
    for (let i = 0; i < 12; i++) await page.clock.runFor(30_000);
    // The window is judged across both pages: the finding is up on Logs already.
    await expect(page.getByTestId("nav-findings-count")).toHaveText("1");
    await page.evaluate(() => (window.location.hash = "#/overview"));
    await expect(page.getByTestId("alert-volume-not-opened")).toBeVisible();
  });

  test("a private whole-server console seeds from the statistics log once: the 15-minute rule fires on open", async ({ page }) => {
    await page.clock.install({ time: START });
    const times = Array.from({ length: 21 }, (_, i) => START - (20 - i) * 60_000);
    const graphs: Responder = () =>
      F.ok({
        timestamps: times,
        graphs: [
          { name: "ipro_daemon_served", data: times.map(() => 100) },
          { name: "ipro_daemon_fallthrough_css", data: times.map((_, i) => 10 + 5 * i) },
          { name: "ipro_daemon_fallthrough_js", data: times.map(() => 10) },
          { name: "ipro_daemon_fallthrough_image", data: times.map(() => 10) },
          { name: "image_rewrites_dropped_due_to_load", data: times.map(() => 0) },
        ],
      });
    const mock = await mockAdmin(
      page,
      ADMIN,
      replies({ stats_json: falling(0), "v1/daemon/health": health, "v1/daemon/stats": daemonStats, graphs }),
    );
    await openConsole(page, ADMIN);
    await expect(page.getByTestId("module-card")).toBeVisible();
    await page.clock.runFor(5_000);
    await expect(page.getByTestId("alert-volume-not-opened")).toContainText("in the last 15 minutes");
    await expect(page.getByTestId("findings-cover")).toHaveCount(0);
    expect(mock.calls("graphs")).toBe(1);
    await page.reload();
    await expect(page.getByTestId("module-card")).toBeVisible();
    await page.clock.runFor(5_000);
    // Once per browser session.
    expect(mock.calls("graphs")).toBe(1);
  });

  test("a console public by configuration reads no history for its findings", async ({ page }) => {
    const { mock } = await open(page, {
      config: { status: 200, body: { config: PUBLIC, effective_config: PUBLIC, scope: "global", host: "" } },
    });
    await expect(page.getByTestId("findings-cover")).toHaveText("Findings cover the time this console has been open.");
    await page.waitForTimeout(500);
    expect(mock.calls("graphs")).toBe(0);
  });

  test("a busy statistics log is no seed, without a retry or an error", async ({ page }) => {
    const { mock, errors } = await open(page, { graphs: { status: 429, body: { error: "busy" } } });
    await expect(page.getByTestId("findings-cover")).toHaveText("Findings cover the time this console has been open.");
    await page.waitForTimeout(1_500);
    expect(mock.calls("graphs")).toBe(1);
    expect(errors).toEqual([]);
  });
});

test.describe("The HTML cache breaker as a finding", () => {
  const SERVE = "Version: 14: on\n\nOptions\n  DaemonHtmlCache (dhc)   serve-variants\n";
  const tripped = F.ok({
    available: true,
    persisted: true,
    state: "content",
    mode: "report-only",
    unreadable: false,
    record: { generation: "3", state: "content", counter: "daemon_html_hit_forbidden_header", trip_time_s: 1790000000 },
    write_pending: false,
  });

  test("a tripped breaker is a warning that marks the product degraded, with the report one click away", async ({ page }) => {
    await open(page, { config: F.ok({ config: SERVE, effective_config: SERVE, scope: "global", host: "" }), html_cache_breaker: tripped });
    const finding = page.getByTestId("alert-html-cache-tripped");
    // The first sample waits for the configuration's answer before it reads the breaker,
    // so the first verdict already has the finding.
    await expect(finding).toContainText("The HTML cache stopped serving stored pages for this host (tripped at 2026-09-21 14:13:20 UTC");
    await expect(finding).toContainText("by daemon_html_hit_forbidden_header).");
    await expect(finding.getByTestId("finding-fix")).toHaveText("Fix: Open the HTML cache report to see why. Re-arm after the cause is fixed.");
    await expect(finding.getByRole("link", { name: "Details" })).toHaveAttribute("href", "#/optimizer?section=html-cache");
    await expect(page.getByTestId("health-summary")).toContainText("Needs attention");
  });

  test("on a console public by configuration the fix says to re-arm from the server itself", async ({ page }) => {
    const text = `${SERVE}  PublicAdminAccess (paa)   True\n`;
    await open(page, { config: F.ok({ config: text, effective_config: text, scope: "global", host: "" }), html_cache_breaker: tripped });
    const finding = page.getByTestId("alert-html-cache-tripped");
    await expect(finding).toBeVisible({ timeout: 10_000 });
    await expect(finding.getByTestId("finding-fix")).toHaveText(
      "Fix: Open the HTML cache report to see why. Re-arm from the server itself after the cause is fixed; the documentation gives the steps.",
    );
    await expect(finding.getByRole("link", { name: "Documentation" })).toHaveAttribute("href", "https://modpagespeed.com/docs/html-cache/#the-breaker");
  });

  test("with the HTML cache off the breaker is never read", async ({ page }) => {
    const { mock } = await open(page, { html_cache_breaker: tripped });
    await page.waitForTimeout(6_000);
    expect(mock.calls("html_cache_breaker")).toBe(0);
    await expect(page.getByTestId("alert-html-cache-tripped")).toHaveCount(0);
  });
});

// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.

// Every page, in both colour schemes, checked with axe-core: no WCAG 2.0, 2.1
// or 2.2 A or AA violation, and headings, landmarks and regions in order.
// Self-contained (support/mock-admin.ts); run after build.sh.

import AxeBuilder from "@axe-core/playwright";
import { expect, test, type Page } from "@playwright/test";
import * as F from "./support/fixtures";
import * as R from "./support/rule-packs-fixtures";
import { noHorizontalScroll } from "./support/layout";
import { NETWORK_ERROR, mockAdmin, openConsole } from "./support/mock-admin";
import { rigPerHostReplies, rigWholeServerReplies } from "./support/rig";

const ok = F.ok;

test.use({ locale: "en-US", timezoneId: "UTC" });

// Both consoles, each with the captures of a running server (support/rig.ts),
// so every page is checked as it reads with data, not as a refusal.
const CONSOLES = [
  { admin: "pagespeed_global_admin", replies: rigWholeServerReplies },
  { admin: "pagespeed_admin", replies: rigPerHostReplies },
] as const;

const ROUTES = [
  "#/overview", "#/savings", "#/statistics", "#/configuration", "#/histograms", "#/caches", "#/console", "#/messages",
  "#/graphs", "#/graphs?counters=all", "#/optimizer", "#/optimizer?section=cache", "#/optimizer?section=work", "#/html-cache", "#/urls",
  "#/urls/detail?url=%2Fhero.png&host=www.example.test&scheme=https", "#/rule-packs", "#/logs", "#/support", "#/about",
  // The "Show all" link only renders once a severity filter is present.
  "#/messages?level=warning",
  "#/messages?level=info",
];

async function ready(page: Page) {
  await expect(page.getByRole("heading", { level: 1 })).toBeVisible();
  await expect(page.locator("main .loading")).toHaveCount(0);
}

async function expectNoViolations(page: Page) {
  const wcag = await new AxeBuilder({ page }).withTags(["wcag2a", "wcag2aa", "wcag21a", "wcag21aa", "wcag22a", "wcag22aa"]).analyze();
  const structure = await new AxeBuilder({ page })
    .withRules(["heading-order", "page-has-heading-one", "landmark-one-main", "landmark-unique", "region"])
    .analyze();
  const report = [...wcag.violations, ...structure.violations].map(
    (v) => `${v.id}: ${v.nodes.map((n) => n.target.join(" ")).join(" | ")}`,
  );
  expect(report).toEqual([]);
}

for (const scheme of ["light", "dark"] as const) {
  test.describe(`Accessibility (${scheme})`, () => {
    test.use({ colorScheme: scheme });

    for (const { admin, replies } of CONSOLES) {
      for (const hash of ROUTES) {
        test(`${admin} ${hash}`, async ({ page }) => {
          await mockAdmin(page, admin, replies());
          await openConsole(page, admin, hash);
          await ready(page);
          await expectNoViolations(page);
        });
      }
    }

    test("the shortcut list", async ({ page }) => {
      await mockAdmin(page, "pagespeed_admin", F.allReplies());
      await openConsole(page, "pagespeed_admin", "#/statistics");
      await ready(page);
      await page.keyboard.press("?");
      await expect(page.getByRole("dialog", { name: "Keyboard shortcuts" })).toBeVisible();
      await expectNoViolations(page);
    });

    test("the sidebar at phone width, drawer open", async ({ page }) => {
      await page.setViewportSize({ width: 390, height: 844 });
      await mockAdmin(page, "pagespeed_global_admin", { ...F.allReplies(), config: F.CONFIG_GLOBAL });
      await openConsole(page, "pagespeed_global_admin", "#/statistics");
      await ready(page);
      await page.getByRole("button", { name: "Toggle menu" }).click();
      await expect(page.getByRole("navigation", { name: "Console pages" })).toBeVisible();
      await expectNoViolations(page);
    });

    test("the whole-server sidebar at desktop width", async ({ page }) => {
      await mockAdmin(page, "pagespeed_global_admin", { ...F.allReplies(), config: F.CONFIG_GLOBAL });
      await openConsole(page, "pagespeed_global_admin", "#/graphs");
      await ready(page);
      await expectNoViolations(page);
    });

    test("the host lens selected, on the URL index and on a page it does not apply to", async ({ page }) => {
      await mockAdmin(page, "pagespeed_global_admin", {
        ...F.allReplies(),
        config: F.CONFIG_GLOBAL,
        "v1/daemon/cache/urls": F.URLS_TWO_PAGES,
      });
      await openConsole(page, "pagespeed_global_admin", "#/urls?lens=www.example.test");
      await ready(page);
      await expectNoViolations(page);
      await openConsole(page, "pagespeed_global_admin", "#/statistics?lens=www.example.test");
      await ready(page);
      await expect(page.getByTestId("host-lens-text")).toBeVisible();
      await expectNoViolations(page);
    });

    test("an alert on the overview", async ({ page }) => {
      await mockAdmin(page, "pagespeed_admin", { ...F.allReplies(), "v1/daemon/health": F.HEALTH_CHECK_FAILING });
      await openConsole(page, "pagespeed_admin");
      await ready(page);
      await expect(page.getByTestId("alert-daemon-check-failed")).toBeVisible();
      await expectNoViolations(page);
    });

    test("findings with a setting to paste, a tab chosen and copied", async ({ page }) => {
      await mockAdmin(
        page,
        "pagespeed_admin",
        {
          ...F.allReplies(),
          config: F.ok({ ...(F.CONFIG_VHOST.body as object), server_type: "nginx" }),
          message_history: F.messageGroups([
            { level: "warning", template: F.ACL_TEMPLATE, count: 1, last_ms: Date.now() - 60_000 },
          ]),
        },
      );
      await openConsole(page, "pagespeed_admin");
      await ready(page);
      const finding = page.getByTestId("alert-admin-exposed");
      await expect(finding.getByTestId("snippet-detected")).toBeVisible();
      await expectNoViolations(page);
      await finding.getByRole("tab", { name: "IIS" }).click();
      await finding.getByTestId("snippet-copy").click();
      await expect(finding.getByTestId("snippet-status")).not.toHaveText("");
      await expectNoViolations(page);
    });

    test("the overview while the optimizer is not answering", async ({ page }) => {
      await mockAdmin(page, "pagespeed_admin", {
        ...F.allReplies(),
        "v1/daemon/health": F.UNREACHABLE,
        "v1/daemon/stats": F.UNREACHABLE,
      });
      await openConsole(page, "pagespeed_admin");
      await ready(page);
      await expect(page.getByTestId("alert-daemon-unreachable")).toBeVisible();
      // The optimizer's state is in its card, one landmark with one name.
      await expect(page.getByRole("region", { name: "Optimizer state" })).toHaveCount(0);
      await expect(page.getByRole("region", { name: /^Optimizer(?! state)/ })).toHaveAttribute(
        "data-testid",
        "optimizer-card",
      );
      await expectNoViolations(page);
    });

    test("findings, with an acknowledged one", async ({ page }) => {
      const now = Date.now();
      await mockAdmin(page, "pagespeed_admin", {
        ...F.allReplies(),
        message_history: F.messageGroups([
          { level: "warning", template: F.ACL_TEMPLATE, count: 1, last_ms: now - 60_000 },
          { level: "warning", template: F.VOLUME_TEMPLATE, count: 1, recent: 1, last_ms: now - 60_000 },
          { level: "warning", template: "Slow origin response for URL", count: 3, recent: 3, last_ms: now - 60_000 },
        ]),
      });
      await openConsole(page, "pagespeed_admin");
      await ready(page);
      await page.getByRole("button", { name: "Acknowledge Admin console reachable from the network" }).click();
      await page.getByTestId("findings-acknowledged").locator("summary").click();
      await expect(page.getByTestId("acknowledged-admin-exposed")).toBeVisible();
      await expectNoViolations(page);
    });

    test("messages with repeats expanded", async ({ page }) => {
      await mockAdmin(page, "pagespeed_admin", { ...F.allReplies(), message_history: F.MESSAGES_REPEATS });
      await openConsole(page, "pagespeed_admin", "#/messages");
      await ready(page);
      await page.getByRole("button", { name: "Show 3 entries" }).click();
      await expect(page.getByTestId("log-entries")).toBeVisible();
      await expectNoViolations(page);
    });

    test("support with the diagnostics shown to copy by hand", async ({ page }) => {
      await page.addInitScript(() => {
        Object.defineProperty(navigator, "clipboard", {
          configurable: true,
          value: { writeText: async () => Promise.reject(new Error("denied")) },
        });
        document.execCommand = (() => false) as typeof document.execCommand;
      });
      await mockAdmin(page, "pagespeed_admin", F.allReplies());
      await openConsole(page, "pagespeed_admin", "#/support");
      await ready(page);
      await page.getByRole("button", { name: "Copy diagnostics" }).click();
      await expect(page.getByLabel("Diagnostics text")).toBeVisible();
      await expectNoViolations(page);
    });

    test("the savings split over real optimizer and module statistics", async ({ page }) => {
      await mockAdmin(page, "pagespeed_global_admin", {
        ...F.allReplies(),
        config: F.CONFIG_GLOBAL,
        stats_json: F.STATS_JSON_GLOBAL,
        "v1/daemon/stats": F.OPT_STATS_PAGE,
      });
      await openConsole(page, "pagespeed_global_admin", "#/savings");
      await ready(page);
      await page.getByTestId("savings-counted").locator("summary").click();
      await expect(page.getByTestId("savings-split-css")).toBeVisible();
      await expect(page.getByTestId("savings-request-classes")).toBeVisible();
      await expectNoViolations(page);
    });

    for (const hash of ["#/overview", "#/savings"]) {
      test(`${hash} with a warming optimizer and its time-base stamps`, async ({ page }) => {
        await mockAdmin(page, "pagespeed_global_admin", {
          ...F.allReplies(),
          config: F.CONFIG_GLOBAL,
          stats_json: F.STATS_JSON_GLOBAL,
          "v1/daemon/stats": F.optStatsStarted(2 * 60_000),
        });
        await openConsole(page, "pagespeed_global_admin", hash);
        await ready(page);
        await expect(page.getByTestId("warming-pill").first()).toBeVisible();
        await expectNoViolations(page);
      });
    }

    test("the savings chart with its window title and in-card legend", async ({ page }) => {
      await mockAdmin(page, "pagespeed_global_admin", {
        ...F.allReplies(),
        config: F.CONFIG_GLOBAL,
        stats_json: F.STATS_JSON_GLOBAL,
        "v1/daemon/stats": F.OPT_STATS_PAGE,
      });
      await openConsole(page, "pagespeed_global_admin", "#/savings");
      await ready(page);
      await expect(page.getByTestId("savings-chart-legend")).toBeVisible({ timeout: 15_000 });
      await expectNoViolations(page);
    });

    test("the savings tables with wider glyphs, on a desktop and as cards on a phone", async ({ page }) => {
      await mockAdmin(page, "pagespeed_global_admin", {
        ...F.allReplies(),
        config: F.CONFIG_GLOBAL,
        stats_json: F.STATS_JSON_GLOBAL,
        "v1/daemon/stats": F.OPT_STATS_PAGE,
      });
      for (const size of [
        { width: 1280, height: 720 },
        { width: 390, height: 844 },
      ]) {
        await page.setViewportSize(size);
        await openConsole(page, "pagespeed_global_admin", "#/savings");
        await ready(page);
        await expect(page.getByTestId("savings-by-host")).toBeVisible();
        // Wider glyphs, like some systems' fonts.
        await page.addStyleTag({ content: "body { letter-spacing: 0.05em; }" });
        if (size.width === 390) {
          // On a phone the by-host table is cards: nothing scrolls sideways, even with wider glyphs.
          const scrolls = await page.getByTestId("savings-by-host-card").locator(".table-scroll").evaluate((el) => el.scrollWidth > el.clientWidth);
          expect(scrolls).toBe(false);
        }
        await expectNoViolations(page);
      }
    });

    test("statistics once counters have moved (rising and falling deltas)", async ({ page }) => {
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
      const mock = await mockAdmin(page, "pagespeed_admin", {
        ...F.allReplies(),
        stats_json: (call) => (call === 0 ? F.STATS_VHOST : secondReply),
      });
      await openConsole(page, "pagespeed_admin", "#/statistics");
      await ready(page);
      await page.getByRole("checkbox", { name: "Change since opened" }).check();
      await page.getByRole("button", { name: "Refresh", exact: true }).click();
      await expect.poll(() => mock.calls("stats_json")).toBeGreaterThanOrEqual(2);
      await expect(page.locator(".delta-pos").first()).toBeVisible();
      await expect(page.locator(".delta-neg").first()).toBeVisible();
      await expectNoViolations(page);
    });

    test("the reconnect banner", async ({ page }) => {
      // config must fail too: if it alone answers, its success can settle
      // after stats_json's failure and clear the banner (a race, not a
      // scheme difference), so the fixture takes the whole server down.
      await mockAdmin(page, "pagespeed_admin", { ...F.allReplies(), config: NETWORK_ERROR, stats_json: NETWORK_ERROR });
      await openConsole(page, "pagespeed_admin", "#/statistics");
      await expect(page.getByTestId("connection-banner")).toBeVisible();
      await expectNoViolations(page);
    });
  });
}

for (const scheme of ["light", "dark"] as const) {
  test.describe(`Accessibility, whole-server URLs (${scheme})`, () => {
    test.use({ colorScheme: scheme });
    test("#/urls populated", async ({ page }) => {
      await mockAdmin(page, "pagespeed_global_admin", {
        ...F.allReplies(),
        config: F.CONFIG_GLOBAL,
        "v1/daemon/cache/urls": F.URLS_TWO_PAGES,
      });
      await openConsole(page, "pagespeed_global_admin", "#/urls");
      await ready(page);
      await expectNoViolations(page);
    });

    test("#/urls/detail populated", async ({ page }) => {
      await mockAdmin(page, "pagespeed_global_admin", {
        ...F.allReplies(),
        config: F.CONFIG_GLOBAL,
        "v1/daemon/cache/alternates": F.ALTERNATES_HERO,
        "v1/daemon/cache/content": F.CONTENT_HERO,
      });
      await openConsole(
        page,
        "pagespeed_global_admin",
        "#/urls/detail?url=%2Fhero.png&host=www.example.test&scheme=https",
      );
      await ready(page);
      await expectNoViolations(page);
    });

    test("#/urls/detail of a rewritten URL, with Look up as", async ({ page }) => {
      await mockAdmin(page, "pagespeed_global_admin", {
        ...F.allReplies(),
        config: F.CONFIG_GLOBAL,
        "v1/daemon/cache/alternates": F.ALTERNATES_HERO,
        "v1/daemon/cache/content": F.CONTENT_HERO,
        cache: F.cacheWithLookup(F.LOOKUP_OPTIMIZED),
      });
      await openConsole(page, "pagespeed_global_admin", "#/urls/detail?url=%2Fa.css.pagespeed.cf.x.css&host=www.example.test&scheme=https");
      await ready(page);
      await page.getByLabel("Look up as").selectOption("custom");
      await expect(page.getByTestId("url-look-as-custom")).toBeVisible();
      await expectNoViolations(page);
    });

    test("#/urls/detail of a page, with its help", async ({ page }) => {
      await mockAdmin(page, "pagespeed_global_admin", {
        ...F.allReplies(),
        config: F.CONFIG_GLOBAL,
        "v1/daemon/cache/alternates": F.ALTERNATES_NOT_IN_INDEX,
        cache: F.cacheWithLookup(),
      });
      await openConsole(page, "pagespeed_global_admin", "#/urls/detail?url=%2Fblog%2Fpost&host=www.example.test&scheme=https");
      await ready(page);
      await expect(page.getByTestId("url-page-help")).toBeVisible();
      await expectNoViolations(page);
    });
  });
}

for (const scheme of ["light", "dark"] as const) {
  test.describe(`Accessibility, whole-server Optimizer Logs (${scheme})`, () => {
    test.use({ colorScheme: scheme });

    test("#/logs populated", async ({ page }) => {
      await mockAdmin(page, "pagespeed_global_admin", {
        ...F.allReplies(),
        config: F.CONFIG_GLOBAL,
        "v1/daemon/logs": F.LOGS_PAGE,
      });
      await openConsole(page, "pagespeed_global_admin", "#/logs");
      await ready(page);
      await expect(page.getByRole("heading", { level: 1, name: "Logs" })).toBeVisible();
      await expectNoViolations(page);
    });

    test("#/logs filtered to errors", async ({ page }) => {
      await mockAdmin(page, "pagespeed_global_admin", {
        ...F.allReplies(),
        config: F.CONFIG_GLOBAL,
        "v1/daemon/logs": F.LOGS_LEVELS,
      });
      await openConsole(page, "pagespeed_global_admin", "#/logs?level=error");
      await ready(page);
      await expect(page.getByTestId("logs-filter-note")).toBeVisible();
      await expectNoViolations(page);
    });

    // axe's scrollable-region-focusable rule only fires when the region
    // actually overflows: 80 rows do, so the keyboard focus the timeline
    // needs is checked for real.
    test("#/logs with a timeline that overflows its box", async ({ page }) => {
      await mockAdmin(page, "pagespeed_global_admin", {
        ...F.allReplies(),
        config: F.CONFIG_GLOBAL,
        "v1/daemon/logs": F.logsStream(80),
      });
      await openConsole(page, "pagespeed_global_admin", "#/logs?source=optimizer&level=debug&group=0");
      await ready(page);
      const timeline = page.getByTestId("logs-timeline");
      await expect(page.getByText("stream entry 79", { exact: true })).toBeVisible();
      expect(await timeline.evaluate((el) => el.scrollHeight > el.clientHeight)).toBe(true);
      await expectNoViolations(page);
    });
  });
}

for (const scheme of ["light", "dark"] as const) {
  test.describe(`Accessibility, Rule packs (${scheme})`, () => {
    test.use({ colorScheme: scheme });
    test("#/rule-packs populated", async ({ page }) => {
      await mockAdmin(page, "pagespeed_admin", { ...F.allReplies(), rule_packs: R.TWO_BY_PACK });
      await openConsole(page, "pagespeed_admin", "#/rule-packs");
      await ready(page);
      await expect(page.getByTestId("rp-decisions")).toBeVisible();
      await expectNoViolations(page);
    });
  });
}

// A box that scrolls must be a named, focusable region (axe's
// scrollable-region-focusable fires only when the content really overflows,
// so these fixtures are long). Wider glyphs and a phone width must neither
// push the page sideways nor hide a column.
const LONG_CONFIG = Array.from(
  { length: 120 },
  (_, i) => `ModPagespeedDomain https://static-${i}.a-rather-long-host-name.example.test/with/a/long/path/segment/${i}`,
).join("\n");

const MANY_HISTOGRAMS = ok({
  histograms: Array.from({ length: 40 }, (_, i) => ({
    name: `image_rewrite_latency_number_${i}_ms`,
    count: 1000 + i, avg: 12.5, stddev: 3.2, min: 1, median: 11, max: 90, p90: 20, p95: 30, p99: 60,
    buckets: Array.from({ length: 30 }, (_, b) => ({ start: b * 5, limit: b * 5 + 5, count: 10 + b })),
  })),
});

for (const scheme of ["light", "dark"] as const) {
  test.describe(`Accessibility, Configuration and Histograms that scroll (${scheme})`, () => {
    test.use({ colorScheme: scheme });

    for (const size of [
      { width: 1280, height: 720 },
      { width: 375, height: 812 },
    ]) {
      test(`#/configuration with long text at ${size.width} px`, async ({ page }) => {
        await page.setViewportSize(size);
        await mockAdmin(page, "pagespeed_admin", {
          ...F.allReplies(),
          config: ok({ config: LONG_CONFIG, effective_config: LONG_CONFIG, scope: "vhost", host: "www.example.test:80" }),
        });
        await openConsole(page, "pagespeed_admin", "#/configuration");
        await ready(page);
        await page.addStyleTag({ content: "body { letter-spacing: 0.05em; }" });
        const region = page.getByRole("region", { name: "Configuration of this host" });
        // A wide screen keeps the text in a box that scrolls; below 768 px the page scrolls it.
        expect(await region.evaluate((el) => el.scrollHeight > el.clientHeight)).toBe(size.width >= 768);
        await expect(region).toHaveAttribute("tabindex", "0");
        expect(await noHorizontalScroll(page)).toBe(true);
        await expectNoViolations(page);
      });

      test(`#/histograms with many wide rows at ${size.width} px`, async ({ page }) => {
        await page.setViewportSize(size);
        await mockAdmin(page, "pagespeed_admin", { ...F.allReplies(), histograms: MANY_HISTOGRAMS });
        await openConsole(page, "pagespeed_admin", "#/histograms");
        await ready(page);
        await page.addStyleTag({ content: "body { letter-spacing: 0.05em; }" });
        const summary = page.getByRole("region", { name: "Histogram summary" });
        await expect(summary).toHaveAttribute("tabindex", "0");
        // The page scrolls the rows at every width, not a box inside it.
        expect(await summary.evaluate((el) => el.scrollHeight > el.clientHeight)).toBe(false);
        // The page itself does not scroll sideways.
        expect(await noHorizontalScroll(page)).toBe(true);
        await expectNoViolations(page);
      });
    }
  });
}

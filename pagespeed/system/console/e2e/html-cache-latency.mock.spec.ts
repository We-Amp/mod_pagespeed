// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.

// The HTML cache panel's "Serving latency" card: percentiles per row from the
// latency histograms, "no samples" rows, the time base, the window from two
// reads (and its restart), and no card for a module without the histograms.
// Self-contained (support/mock-admin.ts); run after build.sh.

import AxeBuilder from "@axe-core/playwright";
import { expect, test, type Page } from "@playwright/test";
import * as F from "./support/fixtures";
import { mockAdmin, openConsole, type Reply } from "./support/mock-admin";

test.use({ locale: "en-US", timezoneId: "UTC" });

const SINCE_MS = Date.UTC(2026, 11, 17, 9, 12);
const SERVE_CACHED = "Version: 15: on\n\nOptions\n  DaemonHtmlCache (dhc)   serve-cached-html\n";

function stats(withLatency: boolean): Reply {
  const base = F.STATS_VHOST.body as { variables: Record<string, number> };
  return F.ok({
    ...base,
    variables: {
      ...base.variables,
      daemon_html_stored: 40,
      daemon_html_served_html: 120,
      ...(withLatency ? { daemon_html_latency_since_ms: SINCE_MS } : {}),
    },
  });
}

const unit = (start: number, count: number) => ({ start, limit: start + 1, count });

/** A histogram in the leaf's JSON shape; percentiles as the module nulls them below five samples. */
function histogram(name: string, buckets: { start: number; limit: number | null; count: number }[], min: number, max: number) {
  const count = buckets.reduce((s, b) => s + b.count, 0);
  const p = count >= 5 ? max : null;
  return { name, count, avg: min, stddev: 0, min, median: p, max, p90: p, p95: p, p99: p, buckets };
}

/** Served pages at 40-45 µs, misses around 2-3 ms, a few uncached; `extra` more served agent pages at 900 µs. */
function histograms(extra = 0, restarted = false) {
  if (restarted) {
    return F.ok({ histograms: [histogram("daemon_html_latency_served_agent_us", [unit(41, 2)], 41, 41)] });
  }
  return F.ok({
    histograms: [
      histogram(
        "daemon_html_latency_served_agent_us",
        [unit(40, 60), unit(42, 30), unit(45, 9), { start: 120, limit: 130, count: 1 }, ...(extra ? [{ start: 900, limit: 910, count: extra }] : [])],
        40,
        extra ? 905 : 125,
      ),
      histogram("daemon_html_latency_served_browser_us", [unit(44, 3)], 44, 44),
      histogram(
        "daemon_html_latency_miss_agent_us",
        [{ start: 2000, limit: 2100, count: 8 }, { start: 2600, limit: 2700, count: 4 }],
        2010,
        2690,
      ),
      histogram("daemon_html_latency_miss_browser_us", [{ start: 3100, limit: 3200, count: 20 }], 3105, 3190),
      histogram("daemon_html_latency_uncached_us", [{ start: 2900, limit: 3000, count: 6 }, { start: 10_000_000, limit: null, count: 1 }], 2900, 12_000_000),
      // Not a latency histogram: ignored by the card.
      histogram("Html Time us Histogram", [unit(10, 5)], 10, 10),
    ],
  });
}

async function ready(page: Page) {
  await expect(page.getByRole("heading", { level: 1, name: "HTML cache (experimental)" })).toBeVisible();
  await expect(page.locator("main .loading")).toHaveCount(0);
}

test("the card shows p50/p90/p99 per row, no samples where there are none, and the time base", async ({ page }, testInfo) => {
  await mockAdmin(page, "pagespeed_admin", {
    ...F.allReplies(),
    config: F.ok({ config: SERVE_CACHED, effective_config: SERVE_CACHED }),
    stats_json: stats(true),
    histograms: histograms(),
  });
  await openConsole(page, "pagespeed_admin", "#/html-cache");
  await ready(page);
  const card = page.getByTestId("html-cache-latency");
  await expect(card.getByRole("heading", { level: 3, name: "Serving latency" })).toBeVisible();
  await expect(page.getByTestId("html-cache-latency-since")).toContainText("Since 2026-12-17 09:12 (");
  await expect(page.getByTestId("html-cache-latency-since").locator("time")).toHaveAttribute("datetime", "2026-12-17T09:12:00.000Z");

  const row = (key: string) => page.getByTestId(`html-cache-latency-row-${key}`);
  // 100 served agent pages: 60 at 40 µs, 30 at 42 µs, 9 at 45 µs, 1 at 125 µs.
  await expect(row("servedAgent").locator("td")).toHaveText(["100", "40.8 µs", "45.0 µs", "125 µs"]);
  // Three samples: a count, no percentiles.
  await expect(row("servedOther").locator("td")).toHaveText(["3", "—", "—", "—"]);
  await expect(row("missAgent").locator("td").first()).toHaveText("12");
  await expect(row("missOther").locator("td").nth(1)).toContainText("ms");
  for (const key of ["ineligible", "markdown"]) {
    await expect(row(key).locator("td")).toHaveText(["no samples"]);
  }
  // One sample in the open top bucket: p90/p99 read as that bucket's range up to the recorded maximum.
  await expect(row("uncached").locator("td")).toHaveText(["7", "2.95 ms", "10.0 s–12.0 s", "10.0 s–12.0 s"]);

  // The distribution of the first row with samples, then of a picked row.
  const chart = page.getByTestId("html-cache-latency-chart");
  await expect(chart.locator("caption")).toHaveText("Distribution: Served from the cache, agents");
  await expect(chart.locator("tbody th").first()).toHaveText("20 µs–50 µs");
  await expect(chart.locator("tbody tr").first().locator("td").first()).toHaveText("99");
  await row("missAgent").getByRole("button").click();
  await expect(chart.locator("caption")).toHaveText("Distribution: Looked up, not served, agents");
  await expect(row("missAgent").getByRole("button")).toHaveAttribute("aria-pressed", "true");
  await expect(chart.locator("tbody th")).toHaveText(["2 ms–5 ms"]);

  const wcag = await new AxeBuilder({ page })
    .include('[data-testid="html-cache-latency"]')
    .withTags(["wcag2a", "wcag2aa", "wcag21a", "wcag21aa", "wcag22a", "wcag22aa"])
    .analyze();
  expect(wcag.violations.map((v) => v.id)).toEqual([]);

  await row("servedAgent").getByRole("button").click();
  await card.scrollIntoViewIfNeeded();
  const shot = testInfo.outputPath("html-cache-latency-card.png");
  await card.screenshot({ path: shot, animations: "disabled" });
  await testInfo.attach("serving latency card", { path: shot, contentType: "image/png" });
});

test("the last minutes come from two reads, and start over when the statistics do", async ({ page }) => {
  await mockAdmin(page, "pagespeed_admin", {
    ...F.allReplies(),
    config: F.ok({ config: SERVE_CACHED, effective_config: SERVE_CACHED }),
    stats_json: stats(true),
    // First read: the baseline; second: 10 more served agent pages at 900 µs; then a restart.
    histograms: (n) => (n === 0 ? histograms() : n === 1 ? histograms(10) : histograms(0, true)),
  });
  // The card reads the histograms every 60 s; the page clock is paused and driven by hand.
  await page.clock.install({ time: SINCE_MS + 3_600_000 });
  await page.clock.pauseAt(SINCE_MS + 3_600_000 + 1_000);
  await openConsole(page, "pagespeed_admin", "#/html-cache");
  await ready(page);
  const card = page.getByTestId("html-cache-latency");
  await card.getByRole("button", { name: "Last 5 minutes" }).click();
  await expect(card.getByRole("button", { name: "Last 5 minutes" })).toHaveAttribute("aria-pressed", "true");
  await expect(page.getByTestId("html-cache-latency-window")).toHaveText("The window starts at the next refresh: two reads are needed.");

  await page.clock.runFor(60_000);
  await expect(page.getByTestId("html-cache-latency-window")).toHaveText(/^Over the last (\d+ s|1 min)\.$/);
  const row = (key: string) => page.getByTestId(`html-cache-latency-row-${key}`);
  // Only the ten pages added between the reads: all in [900, 910).
  await expect(row("servedAgent").locator("td").first()).toHaveText("10");
  await expect(row("servedAgent").locator("td").nth(1)).toHaveText("905 µs");
  await expect(row("missAgent").locator("td")).toHaveText(["no samples"]);
  // "Since start" still shows everything.
  await card.getByRole("button", { name: "Since start" }).click();
  await expect(row("servedAgent").locator("td").first()).toHaveText("110");

  await card.getByRole("button", { name: "Last 5 minutes" }).click();
  await page.clock.runFor(60_000);
  await expect(page.getByTestId("html-cache-latency-window")).toHaveText("The statistics started over; the window starts again.");
  await expect(page.getByTestId("html-cache-latency-row-servedAgent").locator("td")).toHaveText(["no samples"]);
});

test("a module without the latency histograms shows no card and never reads them for it", async ({ page }) => {
  const mock = await mockAdmin(page, "pagespeed_admin", {
    ...F.allReplies(),
    config: F.ok({ config: SERVE_CACHED, effective_config: SERVE_CACHED }),
    stats_json: stats(false),
  });
  await openConsole(page, "pagespeed_admin", "#/html-cache");
  await ready(page);
  await expect(page.getByTestId("html-cache-mode")).toBeVisible();
  await expect(page.getByTestId("html-cache-latency")).toHaveCount(0);
  expect(mock.calls("histograms")).toBe(0);
});

test("histograms that cannot be read show no card", async ({ page }) => {
  await mockAdmin(page, "pagespeed_admin", {
    ...F.allReplies(),
    config: F.ok({ config: SERVE_CACHED, effective_config: SERVE_CACHED }),
    stats_json: stats(true),
    histograms: { status: 500, body: { error: "boom" } },
  });
  await openConsole(page, "pagespeed_admin", "#/html-cache");
  await ready(page);
  await expect(page.getByTestId("html-cache-mode")).toBeVisible();
  await expect(page.getByTestId("html-cache-latency")).toHaveCount(0);
});

test("a later read that fails keeps the last figures and says so", async ({ page }) => {
  await mockAdmin(page, "pagespeed_admin", {
    ...F.allReplies(),
    config: F.ok({ config: SERVE_CACHED, effective_config: SERVE_CACHED }),
    stats_json: stats(true),
    histograms: (n) => (n === 0 ? histograms() : { status: 500, body: { error: "boom" } }),
  });
  await page.clock.install({ time: SINCE_MS + 3_600_000 });
  await openConsole(page, "pagespeed_admin", "#/html-cache");
  await ready(page);
  await expect(page.getByTestId("html-cache-latency-row-servedAgent").locator("td").first()).toHaveText("100");
  await expect(page.getByTestId("html-cache-latency-stale")).toHaveCount(0);
  await page.clock.runFor(60_000);
  await expect(page.getByTestId("html-cache-latency-stale")).toContainText("could not be read");
  await expect(page.getByTestId("html-cache-latency-row-servedAgent").locator("td").first()).toHaveText("100");
});

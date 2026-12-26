// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.

// The HTML cache page's "How quickly pages were answered": the lead from the
// exact shares under 100 ms, the speed bands, the strips on one log axis,
// the table twin with its percentile ladder, the time range, the states, and
// no card for a module without the histograms. Self-contained
// (support/mock-admin.ts); run after build.sh.

import AxeBuilder from "@axe-core/playwright";
import { expect, test, type Page } from "@playwright/test";
import * as F from "./support/fixtures";
import { mockAdmin, nextHistogramsRead, openConsole, type Reply } from "./support/mock-admin";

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
      daemon_html_served_html: 2_460,
      ...(withLatency ? { daemon_html_latency_since_ms: SINCE_MS } : {}),
    },
  });
}

const { two, TWO_HUMPED } = F;
const histograms = F.htmlLatencyHistograms;

async function ready(page: Page) {
  await expect(page.getByRole("heading", { level: 1, name: "HTML cache (experimental)" })).toBeVisible();
  await expect(page.locator("main .loading")).toHaveCount(0);
}

async function open(page: Page, replies: Record<string, unknown> = {}) {
  await mockAdmin(page, "pagespeed_admin", {
    ...F.allReplies(),
    config: F.ok({ config: SERVE_CACHED, effective_config: SERVE_CACHED }),
    stats_json: stats(true),
    histograms: histograms(),
    ...replies,
  });
  await openConsole(page, "pagespeed_admin", "#/html-cache");
  await ready(page);
}

/** A row's figures: its cells without the drawn columns (the bar and the ladder). */
const cells = (page: Page, testid: string) => page.getByTestId(testid).locator("td:not(.bar-col):not(.ladder-col)");

test("the lead names the two shares under 100 ms, and the bands and the table give the same figures", async ({ page }, testInfo) => {
  await open(page);
  const card = page.getByTestId("html-cache-latency");
  await expect(card.getByRole("heading", { level: 2, name: "How quickly pages were answered" })).toBeVisible();
  // Served: 2,449 of 2,460 under 100 ms; looked up, not served: 1,350 of 1,850.
  await expect(page.getByTestId("latency-lead")).toHaveText(
    "Over 99% of pages served from the cache were ready in under 100 ms. Of pages the cache looked up but could not serve, 73% were.",
  );
  // Bands: under 10 ms, under 100 ms, over 1 s (a count), pages.
  await expect(cells(page, "latency-band-served-all")).toHaveText(["91%", "over 99%", "0", "2,460"]);
  await expect(cells(page, "latency-band-served-agents")).toHaveText(["94%", "over 99%", "0", "800"]);
  await expect(cells(page, "latency-band-miss-all")).toHaveText(["73%", "73%", "10", "1,850"]);
  await expect(cells(page, "latency-band-miss-others")).toHaveText(["76%", "76%", "5", "1,250"]);
  await expect(page.getByTestId("latency-band-served-all").locator("th")).toHaveText("All visitors");
  await expect(page.getByTestId("latency-band-served-agents").locator("th")).toHaveText("Known AI agents (by User-Agent)");
  // Each row's bar: its four bands in proportion, a column of the table, hidden from the accessibility tree.
  const bar = page.getByTestId("latency-band-miss-all").locator("td.bar-col .band-bar");
  await expect(bar).toHaveAttribute("aria-hidden", "true");
  await expect(bar.locator(".bar-fill")).toHaveCount(3);
  await expect(page.getByTestId("latency-span")).toHaveText(
    "Each time includes the module's rewrite; for a page not served from the cache it also includes the wait for the origin. The shares are exact.",
  );
  // The card names the range it shows, in the toggle's words.
  await expect(page.getByTestId("latency-range")).toHaveText("Since start");

  // The table twin: pages, p50 / p90 / p99 under the rule at the two digits a bucket holds, the two exact shares.
  await expect(cells(page, "latency-row-served-agents")).toHaveText(["800", "5.6 ms", "5.7 ms", "—", "94%", "over 99%"]);
  await expect(cells(page, "latency-row-miss-others")).toHaveText(["1,250", "2.8 ms", "160 ms", "280 ms", "76%", "76%"]);
  // 18 pages: no percentile and no share, as the bands table prints "n pages" only.
  await expect(cells(page, "latency-row-uncached")).toHaveText(["18", "—", "—", "—", "—", "—"]);
  await expect(page.getByTestId("latency-row-markdown")).toContainText("Sent as stored, not rewritten.");
  // The median of a miss is below the median of a served page; the card leads with neither.
  await expect(page.getByTestId("latency-strips")).toContainText("different pages");
  // No p50 without its row's band shares.
  for (const row of await page.getByTestId("html-cache-latency-table").locator("tbody tr[data-testid]").all()) {
    const values = await row.locator("td:not(.ladder-col)").allTextContents();
    if (values.length > 2 && values[1] !== "—") expect(values.slice(-2).every((v) => v.trim() !== ""), await row.innerText()).toBe(true);
  }
  for (const word of ["faster", "speed-up", "speedup"]) {
    await expect(page.locator("main")).not.toContainText(word, { ignoreCase: true });
  }
  await expect(card).toHaveAttribute("data-source", "module");
  await expect(card).toHaveAttribute("data-window", /since/);

  const wcag = await new AxeBuilder({ page })
    .include('[data-testid="html-cache-latency"]')
    .withTags(["wcag2a", "wcag2aa", "wcag21a", "wcag21aa", "wcag22a", "wcag22aa"])
    .analyze();
  expect(wcag.violations.map((v) => v.id)).toEqual([]);

  await page.getByTestId("latency-not-handled").locator("summary").click();
  await card.scrollIntoViewIfNeeded();
  const shot = testInfo.outputPath("html-cache-latency-card.png");
  await card.screenshot({ path: shot, animations: "disabled" });
  await testInfo.attach("latency card", { path: shot, contentType: "image/png" });
});

test("the strips: one image per row with its label and twin, marks under the rule, and one x for 100 ms in every row", async ({ page }) => {
  await open(page);
  const strips = page.getByTestId("latency-strips");
  await expect(strips).toHaveAttribute("open", "");
  const served = page.getByTestId("latency-strips-others").locator('[data-strip="served-others"] [role="img"]');
  await expect(served).toHaveAttribute("aria-label", /^Served from the cache, Other visitors: 1,660 pages, p50 5\.\d+ ms, p90 \S+ ms, p99 \S+ ms$/);
  await expect(served).toHaveAttribute("aria-describedby", "html-cache-latency-table");
  // 800 pages: p50 and p90 marks, no p99.
  const agents = page.getByTestId("latency-strips-agents").locator('[data-strip="served-agents"]');
  await expect(agents.locator("[data-mark]")).toHaveCount(2);
  await expect(agents.locator('[data-mark="99"]')).toHaveCount(0);
  await expect(agents.locator(".strip-count")).toHaveText("800 pages");
  // Every chart has a table twin: described by one, or a column of one.
  for (const chart of await page.getByTestId("html-cache-latency").locator("[data-chart]").all()) {
    const twin = await chart.evaluate((el) => {
      const id = el.getAttribute("aria-describedby");
      return (id !== null && document.getElementById(id)?.tagName === "TABLE") || el.closest("table") !== null;
    });
    expect(twin).toBe(true);
  }
  // Bins are hover targets, not tab stops.
  await expect(page.getByTestId("html-cache-latency").locator("svg [tabindex]")).toHaveCount(0);

  // The closed rows, in the same grid: 100 ms at the same x as in the open rows.
  const notHandled = page.getByTestId("latency-not-handled");
  await expect(notHandled).not.toHaveAttribute("open", "");
  await notHandled.locator("summary").click();
  const x100 = async (scope: string) => (await page.locator(`[data-testid="${scope}"] line[data-grid="100000"]`).first().boundingBox())!.x;
  expect(Math.abs((await x100("latency-strips-ineligible")) - (await x100("latency-strips-agents")))).toBeLessThan(1);
  expect(Math.abs((await x100("latency-strips-uncached")) - (await x100("latency-strips-others")))).toBeLessThan(1);
  await expect(page.getByTestId("latency-strips-ineligible").locator('[role="img"]')).toHaveAttribute("aria-label", /^Not eligible: 1,025 pages, /);
});

test("from the card's heading the keyboard reaches the table in at most 12 stops", async ({ page }) => {
  await open(page);
  await page.getByTestId("html-cache-latency").locator("h2").evaluate((el: HTMLElement) => {
    el.tabIndex = -1;
    el.focus();
  });
  let stops = 0;
  for (; stops < 12; stops++) {
    await page.keyboard.press("Tab");
    if (await page.evaluate(() => document.activeElement?.querySelector("#html-cache-latency-table") !== null)) break;
  }
  expect(stops).toBeLessThan(12);
});

test("on a phone the bands lead and the strips and the table start closed; at 320 px the marks' values stay inside", async ({ page }) => {
  await page.setViewportSize({ width: 390, height: 844 });
  await open(page);
  await expect(page.getByTestId("latency-lead")).toBeVisible();
  await expect(page.getByTestId("latency-strips")).not.toHaveAttribute("open", "");
  await expect(page.getByTestId("latency-twin")).not.toHaveAttribute("open", "");
  // The bar sits under the row's name; the wide column is hidden.
  await expect(page.getByTestId("latency-band-served-all").locator("th .phone-bar .band-bar")).toBeVisible();
  await expect(page.getByTestId("latency-band-served-all").locator("td.bar-col")).toBeHidden();

  await page.setViewportSize({ width: 320, height: 800 });
  await page.getByTestId("latency-strips").locator("summary").first().click();
  const card = page.getByTestId("html-cache-latency");
  // The first and last tick under each strip.
  await expect(page.locator('[data-strip="served-agents"] .ends')).toHaveText("1 ms1 s");
  for (const plot of await card.locator(".strip-plot").all()) {
    const outer = (await plot.boundingBox())!;
    for (const label of await plot.locator(".mark-label, .ends > span").all()) {
      // A strip in a closed group is not laid out for the reader: only shown values count.
      if (!(await label.isVisible())) continue;
      const b = (await label.boundingBox())!;
      expect(b.x, await label.innerText()).toBeGreaterThanOrEqual(outer.x - 1);
      expect(b.x + b.width, await label.innerText()).toBeLessThanOrEqual(outer.x + outer.width + 1);
    }
  }
  expect(await page.evaluate(() => document.documentElement.scrollWidth)).toBeLessThanOrEqual(320);
});

test("states: no samples yet, and too few pages for a comparison", async ({ page }) => {
  await open(page, { histograms: histograms({ daemon_html_latency_served_agent_us: [] }) });
  await expect(page.getByTestId("latency-empty")).toHaveText("No samples yet.");
  await expect(page.getByTestId("latency-lead")).toHaveCount(0);
});

test("too few pages: no lead figure, counts instead of shares, and 'n pages' under 20", async ({ page }) => {
  await open(page, {
    histograms: histograms({
      daemon_html_latency_served_agent_us: [two(5_600, 50)],
      daemon_html_latency_miss_agent_us: [two(2_600, 12)],
    }),
  });
  await expect(page.getByTestId("latency-lead")).toHaveText("Too few pages for a comparison yet.");
  await expect(cells(page, "latency-band-served-all")).toHaveText(["50 of 50", "50 of 50", "0", "50"]);
  await expect(page.getByTestId("latency-band-served-all").locator(".band-bar")).toHaveCount(0);
  await expect(cells(page, "latency-band-miss-all")).toHaveText(["12 pages"]);
});

test("the time range scopes the card: the last minutes come from two reads, and start over when the statistics do", async ({ page }) => {
  const more = { ...TWO_HUMPED, daemon_html_latency_served_agent_us: [...TWO_HUMPED.daemon_html_latency_served_agent_us, two(900, 10)] };
  const restarted = { daemon_html_latency_served_agent_us: [two(900, 2)] };
  const mock = await mockAdmin(page, "pagespeed_admin", {
    ...F.allReplies(),
    config: F.ok({ config: SERVE_CACHED, effective_config: SERVE_CACHED }),
    stats_json: stats(true),
    histograms: (n) => histograms(n === 0 ? TWO_HUMPED : n === 1 ? more : restarted),
  });
  // The page reads the histograms every 60 s; the page clock is paused and driven by hand.
  await page.clock.install({ time: SINCE_MS + 3_600_000 });
  await page.clock.pauseAt(SINCE_MS + 3_600_000 + 1_000);
  await openConsole(page, "pagespeed_admin", "#/html-cache");
  await ready(page);
  await expect(page.getByTestId("html-cache-latency-since")).toContainText("Since 2026-12-17 09:12 UTC+00:00 (");
  // The timed figures carry their own read time: they are read once a minute, not on the 15 s refresh.
  const readAt = page.getByTestId("html-cache-hist-read");
  await expect(readAt).toHaveText(/^The HTML cache hit rate, flow and timings were read at \d\d:\d\d:\d\d, once a minute; the other figures refresh every 15 s\.$/);
  const firstRead = await readAt.locator("time").textContent();
  await page.getByRole("button", { name: "Last 5 minutes" }).click();
  await expect(page.getByTestId("html-cache-latency-window")).toHaveText("The window starts at the next refresh: two reads are needed.");
  // The card says which range it shows, and that it is still collecting, not that there are no samples.
  await expect(page.getByTestId("latency-range")).toHaveText("Last 5 minutes");
  await expect(page.getByTestId("latency-empty")).toHaveText("Collecting samples for this range.");

  await nextHistogramsRead(page, mock);
  await expect(page.getByTestId("html-cache-latency-window")).toHaveText(/^Over the last (\d+ s|1 min)\.$/);
  await expect(readAt.locator("time")).not.toHaveText(firstRead ?? "");
  // Only the ten pages added between the reads.
  await expect(cells(page, "latency-row-served-agents").first()).toHaveText("10");
  await expect(cells(page, "latency-band-served-all")).toHaveText(["10 pages"]);
  // The card's own window and its text version name the same span as the line above it.
  const span = (await page.getByTestId("html-cache-latency-window").textContent())!.replace(/^Over the last (.*)\.$/, "$1");
  await expect(page.getByTestId("html-cache-latency")).toHaveAttribute("data-window", `over the last ${span}`);
  await page.getByRole("button", { name: "Since start" }).click();
  await expect(cells(page, "latency-row-served-agents").first()).toHaveText("810");

  await page.getByRole("button", { name: "Last 5 minutes" }).click();
  await nextHistogramsRead(page, mock);
  await expect(page.getByTestId("html-cache-latency-window")).toHaveText("The statistics started over; the window starts again.");
  await expect(page.getByTestId("latency-empty")).toHaveText("Collecting samples for this range.");
});

test("a module without the latency histograms shows no card and never reads them for it", async ({ page }) => {
  const mock = await mockAdmin(page, "pagespeed_admin", {
    ...F.allReplies(),
    config: F.ok({ config: SERVE_CACHED, effective_config: SERVE_CACHED }),
    stats_json: stats(false),
  });
  await openConsole(page, "pagespeed_admin", "#/html-cache");
  await ready(page);
  await expect(page.getByTestId("html-cache-lead")).toBeVisible();
  await expect(page.getByTestId("html-cache-latency")).toHaveCount(0);
  expect(mock.calls("histograms")).toBe(0);
});

test("histograms that cannot be read show no card", async ({ page }) => {
  await open(page, { histograms: { status: 500, body: { error: "boom" } } });
  await expect(page.getByTestId("html-cache-lead")).toBeVisible();
  await expect(page.getByTestId("html-cache-latency")).toHaveCount(0);
});

test("a later read that fails keeps the last figures and says so", async ({ page }) => {
  const mock = await mockAdmin(page, "pagespeed_admin", {
    ...F.allReplies(),
    config: F.ok({ config: SERVE_CACHED, effective_config: SERVE_CACHED }),
    stats_json: stats(true),
    histograms: (n) => (n === 0 ? histograms() : { status: 500, body: { error: "boom" } }),
  });
  await page.clock.install({ time: SINCE_MS + 3_600_000 });
  await openConsole(page, "pagespeed_admin", "#/html-cache");
  await ready(page);
  await expect(cells(page, "latency-row-served-agents").first()).toHaveText("800");
  await expect(page.getByTestId("html-cache-latency-stale")).toHaveCount(0);
  await nextHistogramsRead(page, mock);
  await expect(page.getByTestId("html-cache-latency-stale")).toContainText("could not be read");
  await expect(cells(page, "latency-row-served-agents").first()).toHaveText("800");
});

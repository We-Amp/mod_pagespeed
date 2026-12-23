// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.

// The Histograms page: a distribution in every timing row on one shared
// axis, the rows to start from first, names in words over the raw names,
// whole milliseconds where the module records whole milliseconds, and the
// selected row's buckets. Self-contained (support/mock-admin.ts); run after
// build.sh.

import { expect, test, type Page } from "@playwright/test";
import * as F from "./support/fixtures";
import { mockAdmin, openConsole } from "./support/mock-admin";

test.use({ locale: "en-US", timezoneId: "UTC" });

const HOUR = 3_600_000;

/** The page opened directly, on a web server started 6 h ago (or with the statistics answer given). */
async function open(page: Page, stats: Parameters<typeof mockAdmin>[2]["stats_json"] = F.statsDelivered(6 * HOUR)): Promise<void> {
  await mockAdmin(page, "pagespeed_admin", { ...F.allReplies(), histograms: F.HISTOGRAMS, stats_json: stats });
  await openConsole(page, "pagespeed_admin", "#/histograms");
  await expect(page.getByTestId("histograms-timings")).toBeVisible();
}

const row = (page: Page, raw: string) => page.getByTestId(`histogram-row-${raw}`);

test("every timing row has a strip, and every strip is drawn on the one axis in the header", async ({ page }) => {
  await open(page);
  const timings = page.getByTestId("histograms-timings");
  const rows = timings.locator("tr.summary-row");
  const count = await rows.count();
  expect(count).toBeGreaterThanOrEqual(10);
  await expect(timings.locator('[data-chart="strip"]')).toHaveCount(count);
  // One axis: the same gridlines in every strip, at the same x on screen.
  const grids = await timings.locator('[data-chart="strip"]').evaluateAll((strips) =>
    strips.map((s) => [...s.querySelectorAll("line[data-grid]")].map((l) => `${l.getAttribute("data-grid")}@${Math.round(l.getBoundingClientRect().left)}`).join(" ")),
  );
  expect(new Set(grids).size).toBe(1);
  expect(grids[0].split(" ").map((g) => g.split("@")[0])).toEqual(["10", "100", "1000", "10000", "100000", "1000000"]);
  await expect(timings.locator("thead .axis-head")).toHaveText(/1 µs.*10 s/);
  await expect(timings.getByTestId("histograms-axis-note")).toHaveText(
    "Every row shares the time axis above (logarithmic). The mark is p50, where its bucket is narrow enough to place it. A dash: too few samples for that percentile.",
  );
  await expect(timings).toContainText("Each row is drawn to its own height, so compare where the humps are, not how tall.");
});

test("the rows to start from come first, each named in words over its raw name", async ({ page }) => {
  await open(page);
  const start = page.getByTestId("histogram-group-start");
  await expect(start.locator("tr.group-row")).toHaveText("Start here");
  await expect(start.locator("tr.summary-row .row-name")).toHaveText([
    "One page in the rewriter, first byte in to last byte out",
    "The module fetching a CSS, JavaScript or image file to rewrite (not a visitor's request)",
    "Page from the HTML cache, rewrite included",
  ]);
  const rewrite = row(page, "Rewrite Latency Histogram");
  await expect(rewrite.locator(".row-note")).toHaveText("includes waiting for the rest of the page from the origin");
  await expect(rewrite.locator(".row-raw")).toHaveText("Rewrite Latency Histogram");
  await expect(rewrite.locator(".row-raw")).toHaveCSS("font-family", /mono/i);
  await expect(row(page, "html-cache-served").getByRole("link", { name: "More on the HTML cache page" })).toHaveAttribute("href", "#/html-cache");
  await expect(page.getByTestId("histogram-group-reads").locator(".row-name")).toHaveText([
    "Rewrite cache, shared memory",
    "Rewrite cache, cache file",
    "Rewritten files and their inputs",
  ]);
  await expect(page.getByTestId("histogram-group-reads").locator("tr.group-row")).toHaveText("Cache readsHits only.");
  await expect(page.getByTestId("histogram-group-writes").locator("tr.group-row")).toHaveText("Cache writesTime of the write call.");
});

test("a histogram with the whole server's values says so on a host's console", async ({ page }) => {
  const all = (F.HISTOGRAMS.body as { histograms: { name: string }[] }).histograms;
  const marked = all.map((h) => (h.name === "Rewrite Latency Histogram" ? { ...h, server_wide: true } : h));
  await mockAdmin(page, "pagespeed_admin", { ...F.allReplies(), histograms: F.ok({ histograms: marked }), stats_json: F.statsDelivered(6 * HOUR) });
  await openConsole(page, "pagespeed_admin", "#/histograms");
  await expect(row(page, "Rewrite Latency Histogram").getByTestId("scope-chip-server")).toBeVisible();
  await expect(page.getByTestId("scope-chip-server")).toHaveCount(await page.getByTestId("histogram-row-Rewrite Latency Histogram").count());
});

test("a histogram recorded in whole milliseconds shows no decimals and draws nothing left of 100 µs", async ({ page }) => {
  await open(page);
  const rewrite = row(page, "Rewrite Latency Histogram");
  await expect(rewrite.locator("td.num")).toHaveText(["1,100", "2 ms", "5 ms", "25 ms"]);
  // The strip's area: no point off its baseline left of 100 µs (x = 2/7 of the axis, 1 µs to 10 s).
  const d = await rewrite.locator("path.area").getAttribute("d");
  const raised = [...(d ?? "").matchAll(/L([\d.]+),([\d.]+)/g)].map((m) => [Number(m[1]), Number(m[2])]).filter(([, y]) => y < 40);
  expect(raised.length).toBeGreaterThan(0);
  expect(Math.min(...raised.map(([x]) => x))).toBeGreaterThanOrEqual((2 / 7) * 1000 - 0.1);
  const mark = await rewrite.locator('line.mark[data-mark="50"]').getAttribute("x1");
  expect(Number(mark)).toBeGreaterThan((2 / 7) * 1000);
  // The detail: the same in the large strip, and "under 1 ms" in the bucket table.
  const detail = page.getByTestId("histogram-detail");
  await expect(detail.getByRole("heading", { level: 2 })).toHaveText("One page in the rewriter, first byte in to last byte out");
  await expect(detail.locator(".detail-unit")).toContainText("whole milliseconds");
  // The marks say what the table says.
  await expect(detail.locator(".mark-label")).toHaveText(["p50 2 ms", "p90 5 ms", "p99 25 ms"]);
  await detail.getByText("Buckets as a table").click();
  const buckets = detail.locator(".buckets-table tbody tr");
  await expect(buckets.first().locator("th")).toHaveText("under 1 ms");
  await expect(buckets.first().locator("td")).toHaveText(["300", "27.3%", "27.3%"]);
  await expect(buckets.last().locator("td").last()).toHaveText("100%");
  expect(await detail.locator(".strip-svg").evaluate((el) => el.getBoundingClientRect().height)).toBe(110);
});

test("a p50 known only as a bound reads 'under 1 ms' and draws no mark, in its row or in the detail", async ({ page }) => {
  await open(page);
  const backend = row(page, "Backend Fetch First Byte Latency Histogram");
  await expect(backend.locator("td.num")).toHaveText(["100", "under 1 ms", "2 ms", "—"]);
  await expect(backend.locator('[data-chart="strip"]')).toBeVisible();
  await expect(backend.locator('line.mark[data-mark="50"]')).toHaveCount(0);
  await backend.getByRole("button").click();
  const detail = page.getByTestId("histogram-detail");
  await expect(detail.getByRole("heading", { level: 2 })).toHaveText("Backend Fetch First Byte Latency Histogram");
  await expect(detail.locator('line.mark[data-mark="90"]')).toHaveCount(1);
  await expect(detail.locator('line.mark[data-mark="50"]')).toHaveCount(0);
  await expect(detail.locator(".mark-label")).toHaveText(["p90 2 ms"]);
});

test("each row's strip is described by its own row, not the whole table", async ({ page }) => {
  await open(page);
  const strips = page.getByTestId("histograms-timings").locator('[data-chart="strip"]');
  const refs = await strips.evaluateAll((list) =>
    list.map((s) => {
      const id = s.getAttribute("aria-describedby") ?? "";
      const target = document.getElementById(id);
      return { id, row: target === s.closest("tr") };
    }),
  );
  expect(refs.length).toBeGreaterThanOrEqual(10);
  expect(new Set(refs.map((r) => r.id)).size).toBe(refs.length);
  expect(refs.every((r) => r.row)).toBe(true);
});

test("at desk width the timings are not kept in a frame either, and a row's detail comes into view", async ({ page }) => {
  await page.setViewportSize({ width: 1440, height: 500 });
  await open(page);
  const frame = page.getByRole("region", { name: "Histogram summary" });
  const [frameHeight, tableHeight] = await frame.evaluate((el) => [el.clientHeight, el.querySelector("table")!.getBoundingClientRect().height]);
  expect(Math.abs(frameHeight - tableHeight)).toBeLessThanOrEqual(2);
  await page.evaluate(() => window.scrollTo(0, 0));
  await row(page, "Rewrite Latency Histogram").getByRole("button").click();
  await expect(page.getByTestId("histogram-detail")).toBeInViewport();
});

test("on a phone the timings are not kept in a frame: the page scrolls them", async ({ page }) => {
  await page.setViewportSize({ width: 390, height: 844 });
  await open(page);
  const frame = page.getByRole("region", { name: "Histogram summary" });
  const [frameHeight, tableHeight] = await frame.evaluate((el) => [el.clientHeight, el.querySelector("table")!.getBoundingClientRect().height]);
  expect(frameHeight).toBeGreaterThan(844);
  expect(Math.abs(frameHeight - tableHeight)).toBeLessThanOrEqual(2);
});

test("under 20 samples a row is drawn in neutral and every percentile is a dash", async ({ page }) => {
  await open(page);
  const few = row(page, "file_cache_hit_latency_us");
  await expect(few.locator(".strip")).toHaveAttribute("data-tone", "part-neutral");
  const cells = few.locator("td.num");
  await expect(cells).toHaveText(["12", "—", "—", "—"]);
  await expect(cells.nth(1)).toHaveAttribute("title", "Too few samples");
  await expect(row(page, "shm_cache_hit_latency_us").locator(".strip")).toHaveAttribute("data-tone", "part-1");
});

test("lookup counts are not in the default view; sizes and CLS have their own tables", async ({ page }) => {
  await open(page);
  const hidden = page.getByTestId("histograms-not-informative");
  await expect(hidden).not.toHaveAttribute("open");
  await expect(row(page, "shm_cache_get_count")).toBeHidden();
  await hidden.locator("summary").click();
  await expect(row(page, "shm_cache_get_count")).toBeVisible();
  const sizes = page.getByTestId("histograms-sizes");
  await expect(row(page, "file_cache_insert_size_bytes")).toBeVisible();
  await expect(sizes.locator("thead .axis-head")).toContainText("1 KB");
  await expect(page.getByTestId("histograms-timings").getByTestId("histogram-row-file_cache_insert_size_bytes")).toHaveCount(0);
  // CLS is recorded times 1,000: shown divided.
  const cls = row(page, "Beacon Reported CLS (milli-units)");
  await expect(cls.locator(".row-name")).toHaveText("CLS");
  await expect(cls.locator("td.num").nth(1)).toHaveText("0.050");
});

test("a row is chosen with the keyboard, and the head says how far back the figures go", async ({ page }) => {
  await open(page);
  // Opened directly: the page reads the start time itself, at once.
  await expect(page.getByTestId("histograms-since")).toHaveText("Since the web server started 6 h ago · select a row to see its buckets", { timeout: 3_000 });
  const shm = row(page, "shm_cache_hit_latency_us").getByRole("button");
  await expect(shm).toHaveAttribute("aria-pressed", "false");
  await shm.focus();
  await page.keyboard.press("Enter");
  await expect(shm).toHaveAttribute("aria-pressed", "true");
  await expect(row(page, "shm_cache_hit_latency_us")).toHaveClass(/selected/);
  await expect(row(page, "shm_cache_hit_latency_us")).toHaveCSS("box-shadow", /inset/);
  await expect(page.getByTestId("histogram-detail").getByRole("heading", { level: 2 })).toHaveText("Rewrite cache, shared memory: reads");
});

test("without a start time the head says 'last started'", async ({ page }) => {
  await open(page, { status: 500, body: "Internal Server Error" });
  await expect(page.getByTestId("histograms-since")).toHaveText("Since the web server last started · select a row to see its buckets");
});

test("without a sample the page says since when: after a reload, that the web server reloaded", async ({ page }) => {
  const empty = async (stats: Parameters<typeof mockAdmin>[2]["stats_json"], text: string) => {
    await mockAdmin(page, "pagespeed_admin", { ...F.allReplies(), histograms: F.ok({ histograms: [] }), stats_json: stats });
    await openConsole(page, "pagespeed_admin", "#/histograms");
    await expect(page.getByTestId("histograms-empty")).toHaveText(`${text} They come with the pages and files the module handles.`);
  };
  const reloaded = { server_start_ms: Date.now() - 9 * 24 * HOUR, server_reload_generation: 1 };
  await empty(F.statsDelivered(2 * HOUR, reloaded), "No histogram samples since the web server reloaded 2 h ago.");
  await page.goto("about:blank");
  await empty(F.statsDelivered(6 * HOUR), "No histogram samples since the web server started 6 h ago.");
  await page.goto("about:blank");
  await empty({ status: 500, body: "Internal Server Error" }, "No histogram samples since the web server last started.");
});

test("without a sample the start is read afresh, not taken from another page's earlier answer", async ({ page }) => {
  let reloaded = false;
  await mockAdmin(page, "pagespeed_admin", {
    ...F.allReplies(),
    histograms: F.ok({ histograms: [] }),
    stats_json: F.statsDelivered(6 * HOUR, (): Record<string, number> => {
      const now = Date.now();
      return reloaded ? { process_start_ms: now - 2 * 60_000, server_start_ms: now - 6 * HOUR, server_reload_generation: 1 } : {};
    }),
  });
  await openConsole(page, "pagespeed_admin", "#/statistics");
  await expect(page.getByRole("heading", { level: 1, name: "Statistics" })).toBeVisible();
  await expect(page.getByTestId("page-updated")).toBeVisible();
  reloaded = true;
  await page.evaluate(() => (location.hash = "#/histograms"));
  await expect(page.getByTestId("histograms-empty")).toContainText("since the web server reloaded 2 min ago");
});

test("the first start time is read afresh with samples too: the page opened just after a reload", async ({ page }) => {
  let reloaded = false;
  await mockAdmin(page, "pagespeed_admin", {
    ...F.allReplies(),
    histograms: F.HISTOGRAMS,
    stats_json: F.statsDelivered(6 * HOUR, (): Record<string, number> => {
      const now = Date.now();
      return reloaded ? { process_start_ms: now - 2 * 60_000, server_start_ms: now - 6 * HOUR, server_reload_generation: 1 } : {};
    }),
  });
  await openConsole(page, "pagespeed_admin", "#/statistics");
  await expect(page.getByRole("heading", { level: 1, name: "Statistics" })).toBeVisible();
  await expect(page.getByTestId("page-updated")).toBeVisible();
  reloaded = true;
  await page.evaluate(() => (location.hash = "#/histograms"));
  await expect(page.getByTestId("histograms-since")).toContainText("Since the web server reloaded 2 min ago", { timeout: 3_000 });
});

test("the search finds a row by its name in words", async ({ page }) => {
  await open(page);
  await page.getByRole("searchbox", { name: "Filter histograms by name" }).fill("shared memory");
  await expect(page.getByTestId("histograms-timings").locator("tr.summary-row")).toHaveCount(2);
  await expect(page.getByTestId("histograms-count-status")).toHaveText(/^2 of \d+ histograms$/);
});

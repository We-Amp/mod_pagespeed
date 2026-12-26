// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.

import { expect, test, type Locator, type Page } from "@playwright/test";
import { LABEL_INSET, chartDrawing, restartMarkers, valueAxisFit, valueAxisMin } from "./support/chart-axis";
import { mockAdmin, openConsole, type MockAdmin } from "./support/mock-admin";
import * as F from "./support/fixtures";

test.use({ locale: "en-US", timezoneId: "UTC" });

/** stats_json whose num_flushes the caller sequences; carries the gauges field. */
const flushing = (n: number) => ({
  status: 200,
  body: { variables: { num_flushes: n }, timestamp_ms: 1_790_000_000_000, gauges: [] },
});

/** stats_json without the gauges field, like a module that predates it. */
const flushingWithoutGauges = (n: number) => ({
  status: 200,
  body: { variables: { num_flushes: n }, timestamp_ms: 1_790_000_000_000 },
});

/** The live-only tag's text: "Live only" on screen, the rest for assistive technology. */
const LIVE_ONLY_NAME = "Live only — no logged history; samples since this page opened";

test("a fresh page draws the logged history immediately", async ({ page }) => {
  const mock = await mockAdmin(page, "pagespeed_admin", {
    config: F.CONFIG_VHOST,
    stats_json: (n: number) => flushing(100 + n * 10),
    graphs: F.graphsReply(["num_flushes", "cache_hits"]),
  });
  await openConsole(page, "pagespeed_admin", "#/graphs?counters=all");
  // Log points on the first paint: the one-minute cadence cannot come from
  // the five-second live poll, and no second statistics sample was needed.
  await expect(page.getByRole("img", { name: /num_flushes \(per second\)/ })).toBeVisible();
  await expect(page.getByRole("img", { name: /cache_hits \(per second\)/ })).toBeVisible();
  expect(mock.calls("graphs")).toBe(1);
});

test("a chart of a counter that holds the whole server's value says so on a host's console", async ({ page }) => {
  await mockAdmin(page, "pagespeed_admin", {
    config: F.CONFIG_VHOST,
    stats_json: F.ok({ variables: { num_flushes: 4, file_cache_hits: 9 }, timestamp_ms: 1_790_000_000_000, server_wide: ["file_cache_hits"] }),
    graphs: F.graphsReply(["num_flushes", "file_cache_hits"]),
  });
  await openConsole(page, "pagespeed_admin", "#/graphs?counters=all");
  await expect(page.getByTestId("graph-card-file_cache_hits").getByTestId("scope-chip-server")).toBeVisible();
  await expect(page.getByTestId("graph-card-num_flushes")).toBeVisible();
  await expect(page.getByTestId("graph-card-num_flushes").getByTestId("scope-chip-server")).toHaveCount(0);
});

test("the statistics log is reread at most once per minute", async ({ page }) => {
  const mock = await mockAdmin(page, "pagespeed_admin", {
    config: F.CONFIG_VHOST,
    stats_json: (n: number) => flushing(100 + n * 10),
    graphs: F.graphsReply(["num_flushes"]),
  });
  await openConsole(page, "pagespeed_admin", "#/graphs?counters=all");
  // Several statistics polls later the log has still been read exactly once:
  // it gains one sample per logging interval, so faster rereads buy nothing.
  await expect.poll(() => mock.calls("stats_json"), { timeout: 20_000 }).toBeGreaterThanOrEqual(3);
  expect(mock.calls("graphs")).toBe(1);
});

test("the live tail merges into the logged series", async ({ page }) => {
  const mock = await mockAdmin(page, "pagespeed_admin", {
    config: F.CONFIG_VHOST,
    stats_json: (n: number) => flushing(100 + n * 10),
    graphs: F.graphsReply(["num_flushes"]),
  });
  await openConsole(page, "pagespeed_admin", "#/graphs?counters=all");
  await expect.poll(() => mock.calls("stats_json"), { timeout: 15_000 }).toBeGreaterThanOrEqual(2);
  // The newest live value is a rate per second: finite, with the unit. The
  // exact figure depends on poll spacing, so the shape is asserted, never
  // the value.
  const chart = page.getByRole("img", { name: /num_flushes \(per second\)/ });
  await expect(chart).toHaveAccessibleName(/latest [0-9.]+\/s/);
  await expect(
    page.getByTestId("graph-card-num_flushes").getByTestId("graph-live-since"),
  ).toHaveText(/^Live since \d{2}:\d{2}:\d{2}\.$/);
});

test("only samples inside the selected range are drawn", async ({ page }) => {
  // One logged sample older than a 15-minute range and one inside it, both
  // stamped at request time: the out-of-range one must not count.
  await mockAdmin(page, "pagespeed_admin", {
    config: F.CONFIG_VHOST,
    stats_json: flushingWithoutGauges(200),
    graphs: () => {
      const now = Date.now();
      return {
        status: 200,
        body: { timestamps: [now - 20 * 60_000, now - 2 * 60_000, now - 60_000], variables: { num_flushes: [100, 140, 150] } },
      };
    },
  });
  await openConsole(page, "pagespeed_admin", "#/graphs?counters=all");
  const chart = page.getByRole("img", { name: /^num_flushes:/ });
  await expect(chart).toBeVisible();
  await page.getByRole("button", { name: "Auto-refresh · 5 s" }).click();
  await page.getByLabel("Time range").selectOption("15");
  // The text alternative counts the points: two in-range log samples plus the
  // one live sample — the 20-minute-old log sample is not drawn.
  await expect(chart).toHaveAccessibleName(/latest 200, 3 points/);
});

test("a counter reset shows a gap, never a negative spike", async ({ page }) => {
  const mock = await mockAdmin(page, "pagespeed_admin", {
    config: F.CONFIG_VHOST,
    stats_json: (n: number) => flushing([100, 150, 50][Math.min(n, 2)]),
    graphs: F.graphsReply(["num_flushes"]),
  });
  await openConsole(page, "pagespeed_admin", "#/graphs?counters=all");
  await expect.poll(() => mock.calls("stats_json"), { timeout: 20_000 }).toBeGreaterThanOrEqual(3);
  await page.getByRole("button", { name: "Auto-refresh · 5 s" }).click();
  const card = page.getByTestId("graph-card-num_flushes");
  // The rate right after the reset is a gap in the series: the raw table
  // draws it as a dash, while "Latest" and the chart's text alternative
  // still name the newest rate before the gap.
  await card.getByText("Raw data").click();
  const rows = card.getByRole("row");
  await expect(rows.last()).toContainText("—");
  await expect(rows.nth(-2)).toContainText("/s");
  const latest = card.getByTestId("graph-latest");
  await expect(latest).toHaveText(/^[0-9.]+\/s$/);
  const latestText = (await latest.textContent())?.trim() ?? "";
  const escaped = latestText.replace(/[.*+?^${}()|[\]\\/]/g, "\\$&");
  await expect(card.getByRole("img")).toHaveAccessibleName(new RegExp(`latest ${escaped}`));
});

test("a gauge that goes down is drawn raw: no delta, no gap", async ({ page }) => {
  const mock = await mockAdmin(page, "pagespeed_admin", {
    config: F.CONFIG_VHOST,
    stats_json: (n: number) => ({
      status: 200,
      body: {
        variables: { inflight: [100, 50, 25][Math.min(n, 2)], num_flushes: 100 + n * 10 },
        timestamp_ms: 1_790_000_000_000,
        gauges: ["inflight"],
      },
    }),
    graphs: F.graphsReply(["num_flushes"]),
  });
  await openConsole(page, "pagespeed_admin", "#/graphs?counters=all");
  await expect.poll(() => mock.calls("stats_json"), { timeout: 20_000 }).toBeGreaterThanOrEqual(3);
  // Raw falling values: never a difference, never a gap, title unmarked.
  const card = page.getByTestId("graph-card-inflight");
  const chart = card.getByRole("img", { name: /^inflight:/ });
  await expect(chart).toHaveAccessibleName(/latest 25/);
  await expect(card.getByTestId("graph-latest")).toHaveText("25");
  // The plain counter next to it is still rated.
  await expect(page.getByRole("img", { name: /num_flushes \(per second\)/ })).toBeVisible();
});

/**
 * How many of a chart's canvas pixels are opaque and within a few levels of
 * `colour` ("#rrggbb" or "rgb(r, g, b)"): the line's ink in that colour. The
 * light fill under a line is translucent and never counts.
 */
async function inkOf(chart: Locator, colour: string, tolerance = 24): Promise<number> {
  return chart.locator("canvas").first().evaluate((canvas: HTMLCanvasElement, [colour, tolerance]: [string, number]) => {
    const hex = /^#([0-9a-f]{6})$/i.exec(colour.trim());
    const target = hex
      ? [0, 8, 16].map((shift) => (parseInt(hex[1], 16) >> (16 - shift)) & 255)
      : (colour.match(/\d+/g) ?? []).slice(0, 3).map(Number);
    const { data } = canvas.getContext("2d")!.getImageData(0, 0, canvas.width, canvas.height);
    let count = 0;
    for (let i = 0; i < data.length; i += 4) {
      if (data[i + 3] < 200) continue;
      if (Math.max(...[0, 1, 2].map((c) => Math.abs(data[i + c] - target[c]))) <= tolerance) count++;
    }
    return count;
  }, [colour, tolerance] as [string, number]);
}

/** How close a pixel must be to a colour to count as the core of a line in it. */
const LEFT_OVER = 8;

/** A token's value on the page, as the chart reads it. */
async function token(page: Page, name: string): Promise<string> {
  return page.evaluate((name) => getComputedStyle(document.documentElement).getPropertyValue(name).trim(), name);
}

/** A system colour as the page paints it now. */
async function systemColour(page: Page, keyword: string): Promise<string> {
  return page.evaluate((keyword) => {
    const probe = document.createElement("span");
    probe.style.cssText = `forced-color-adjust:none;color:${keyword}`;
    document.body.append(probe);
    const value = getComputedStyle(probe).color;
    probe.remove();
    return value;
  }, keyword);
}

test("a chart is drawn again in the new colours when the scheme or forced colours change", async ({ page }) => {
  await page.emulateMedia({ colorScheme: "light", forcedColors: "none" });
  const mock = await mockAdmin(page, "pagespeed_admin", {
    config: F.CONFIG_VHOST,
    stats_json: (n: number) => flushing(100 + n * 10),
    graphs: F.graphsReply(["num_flushes"]),
  });
  await openConsole(page, "pagespeed_admin", "#/graphs?counters=all");
  await expect.poll(() => mock.calls("stats_json"), { timeout: 15_000 }).toBeGreaterThanOrEqual(2);
  // Stop polling, so every redraw below is the scheme change's.
  await page.getByRole("button", { name: "Auto-refresh · 5 s" }).click();
  const chart = page.getByTestId("graph-card-num_flushes").locator(".ts-chart");
  const light = await token(page, "--ps-chart-1");
  await expect.poll(() => inkOf(chart, light)).toBeGreaterThan(0);

  await page.emulateMedia({ colorScheme: "dark", forcedColors: "none" });
  const dark = await token(page, "--ps-chart-1");
  expect(dark).not.toBe(light);
  // A series keeps its hue in both schemes, a lighter or darker step of it, so
  // the soft edge of one scheme's line can come near the other's colour: a
  // line is looked for by its core, at a tight tolerance.
  await expect.poll(() => inkOf(chart, dark, LEFT_OVER)).toBeGreaterThan(0);
  await expect.poll(() => inkOf(chart, light, LEFT_OVER), { message: "no line is left in the light scheme's colour" }).toBe(0);

  // Forced colours: the line takes the palette's highlight colour.
  await page.emulateMedia({ colorScheme: "dark", forcedColors: "active" });
  const highlight = await systemColour(page, "Highlight");
  await expect.poll(() => inkOf(chart, highlight)).toBeGreaterThan(0);

  await page.emulateMedia({ colorScheme: "light", forcedColors: "none" });
  await expect.poll(() => inkOf(chart, light, LEFT_OVER)).toBeGreaterThan(0);
  await expect.poll(() => inkOf(chart, dark, LEFT_OVER), { message: "no line is left in the dark scheme's colour" }).toBe(0);
});

test("a chart card shows its latest value as a figure in its head", async ({ page }) => {
  const mock = await mockAdmin(page, "pagespeed_admin", {
    config: F.CONFIG_VHOST,
    stats_json: (n: number) => flushing(100 + n * 10),
    graphs: F.graphsReply(["num_flushes"]),
  });
  await openConsole(page, "pagespeed_admin", "#/graphs?counters=all");
  await expect.poll(() => mock.calls("stats_json"), { timeout: 15_000 }).toBeGreaterThanOrEqual(2);
  const card = page.getByTestId("graph-card-num_flushes");
  const title = card.getByRole("heading", { name: /num_flushes/ });
  const latest = card.getByTestId("graph-latest");
  await expect(latest).toHaveText(/^[0-9.]+\/s$/);
  // Its tooltip names when the sample was taken.
  await expect(latest).toHaveAttribute("title", /^\d{4}-\d\d-\d\dT\d\d:\d\d:\d\d/);
  // Above the chart, larger than the title, on its own line under the title.
  const [t, l, plot] = await Promise.all([title.boundingBox(), latest.boundingBox(), card.locator(".ts-chart").boundingBox()]);
  expect(l!.y + l!.height).toBeLessThanOrEqual(plot!.y);
  expect(l!.y).toBeGreaterThanOrEqual(t!.y + t!.height - 1);
  const size = (el: Locator) => el.evaluate((e) => parseFloat(getComputedStyle(e).fontSize));
  expect(await size(latest)).toBeGreaterThan(await size(title));
  // Min and max stay in the line under the chart.
  await expect(card.locator(".summary")).toHaveText(/^Min: \S+\s+· Max: /);
});

test("a counter the log does not have is marked live-only", async ({ page }) => {
  await mockAdmin(page, "pagespeed_admin", {
    config: F.CONFIG_VHOST,
    stats_json: (n: number) => flushing(100 + n * 10),
    graphs: F.graphsReply(["cache_hits"]),
  });
  await openConsole(page, "pagespeed_admin", "#/graphs?counters=all");
  const card = page.getByTestId("graph-card-num_flushes");
  await expect(card.getByTestId("graph-live-only")).toHaveText(LIVE_ONLY_NAME);
  // The logged counter carries no such tag.
  await expect(page.getByTestId("graph-card-cache_hits").getByTestId("graph-live-only")).toHaveCount(0);
});

/** stats_json with four counters; the caller's history logs some of them. */
const fourCounters = (n: number) => ({
  status: 200,
  body: {
    variables: { aaa_live: n, cache_hits: 10 + n, num_flushes: 100 + n * 10, zzz_live: 2 * n },
    timestamp_ms: 1_790_000_000_000,
    gauges: [],
  },
});

/** The cards' counter names, in page order. */
const cardOrder = (page: Page) =>
  page.locator('[data-testid^="graph-card-"]').evaluateAll((els) => els.map((e) => e.getAttribute("data-testid")!.slice("graph-card-".length)));

test("all counters: one note says how many have logged history, and those come first", async ({ page }) => {
  await mockAdmin(page, "pagespeed_admin", {
    config: F.CONFIG_VHOST,
    stats_json: fourCounters,
    graphs: F.graphsReply(["num_flushes", "cache_hits"]),
  });
  await openConsole(page, "pagespeed_admin", "#/graphs?counters=all");
  const note = page.getByTestId("graphs-history-note");
  await expect(note).toHaveText(
    "History is logged for 2 of these counters. The others show only the samples taken while this page is open.",
  );
  await expect(note).toHaveCount(1);
  // Logged first, then live-only; by name within each group.
  await expect.poll(() => cardOrder(page)).toEqual(["cache_hits", "num_flushes", "aaa_live", "zzz_live"]);
  // The note sits above the first card.
  const [n, first] = await Promise.all([note.boundingBox(), page.getByTestId("graph-card-cache_hits").boundingBox()]);
  expect(n!.y + n!.height).toBeLessThanOrEqual(first!.y);
  // No card repeats a sentence: a live-only card has a short tag in its head.
  await expect(page.getByText("No logged history for this counter.")).toHaveCount(0);
  for (const name of ["aaa_live", "zzz_live"]) {
    const card = page.getByTestId(`graph-card-${name}`);
    const tag = card.getByTestId("graph-live-only");
    await expect(tag).toHaveText(LIVE_ONLY_NAME);
    // On screen it reads "Live only"; the rest is read out, not shown.
    await expect(tag.locator(".visually-hidden")).toHaveText(" — no logged history; samples since this page opened");
    expect(await tag.evaluate((e) => (e.firstChild as Text).data)).toBe("Live only");
    // In the head: above the plot area, on the "Latest" line.
    const [t, latest] = await Promise.all([tag.boundingBox(), card.getByTestId("graph-latest").boundingBox()]);
    expect(t!.y).toBeLessThan(latest!.y + latest!.height);
    expect(t!.y + t!.height).toBeGreaterThan(latest!.y);
  }
  for (const name of ["cache_hits", "num_flushes"]) {
    await expect(page.getByTestId(`graph-card-${name}`).getByTestId("graph-live-only")).toHaveCount(0);
  }
  // A filter counts only the counters it shows.
  await page.getByLabel("Filter graphs").fill("_live");
  await expect(note).toHaveText(
    "No history is logged for these counters. They show only the samples taken while this page is open.",
  );
  await page.getByLabel("Filter graphs").fill("num_");
  await expect(note).toHaveCount(0);
});

test("all counters: no note when every counter has logged history", async ({ page }) => {
  await mockAdmin(page, "pagespeed_admin", {
    config: F.CONFIG_VHOST,
    stats_json: fourCounters,
    graphs: F.graphsReply(["aaa_live", "cache_hits", "num_flushes", "zzz_live"]),
  });
  await openConsole(page, "pagespeed_admin", "#/graphs?counters=all");
  await expect(page.getByTestId("graph-card-zzz_live")).toBeVisible();
  await expect.poll(() => cardOrder(page)).toEqual(["aaa_live", "cache_hits", "num_flushes", "zzz_live"]);
  await expect(page.getByTestId("graphs-history-note")).toHaveCount(0);
  await expect(page.getByTestId("graph-live-only")).toHaveCount(0);
});

test("all counters: a history read that failed keeps its notice and claims no count", async ({ page }) => {
  await mockAdmin(page, "pagespeed_admin", {
    config: F.CONFIG_VHOST,
    stats_json: fourCounters,
    graphs: { status: 500, body: { error: "boom" } },
  });
  await openConsole(page, "pagespeed_admin", "#/graphs?counters=all");
  await expect(page.getByTestId("graphs-history-failed")).toBeVisible();
  await expect(page.getByTestId("graph-card-aaa_live").getByTestId("graph-live-only")).toHaveText(LIVE_ONLY_NAME);
  await expect(page.getByTestId("graphs-history-note")).toHaveCount(0);
});

test("all counters on a phone: the note and the tags fit the width", async ({ page }) => {
  await page.setViewportSize({ width: 375, height: 812 });
  await mockAdmin(page, "pagespeed_admin", {
    config: F.CONFIG_VHOST,
    stats_json: fourCounters,
    graphs: F.graphsReply(["num_flushes", "cache_hits"]),
  });
  await openConsole(page, "pagespeed_admin", "#/graphs?counters=all");
  const note = page.getByTestId("graphs-history-note");
  await expect(note).toBeVisible();
  const card = page.getByTestId("graph-card-aaa_live");
  const tag = card.getByTestId("graph-live-only");
  await expect(tag).toBeVisible();
  const [c, t, n] = await Promise.all([card.boundingBox(), tag.boundingBox(), note.boundingBox()]);
  // The tag stays inside its card; the note inside the window.
  expect(t!.x).toBeGreaterThanOrEqual(c!.x);
  expect(t!.x + t!.width).toBeLessThanOrEqual(c!.x + c!.width);
  expect(n!.x + n!.width).toBeLessThanOrEqual(375);
  // Nothing scrolls sideways.
  expect(await page.evaluate(() => document.documentElement.scrollWidth)).toBeLessThanOrEqual(375);
});

test("more than 48 counters page through a show-more button", async ({ page }) => {
  const many = {
    status: 200,
    body: {
      variables: Object.fromEntries(
        Array.from({ length: 50 }, (_, i) => [`var_${String(i).padStart(2, "0")}`, i + 1]),
      ),
      timestamp_ms: 1_790_000_000_000,
    },
  };
  await mockAdmin(page, "pagespeed_admin", {
    config: F.CONFIG_VHOST,
    stats_json: many,
    graphs: F.graphsReply(["var_00"]),
  });
  await openConsole(page, "pagespeed_admin", "#/graphs?counters=all");
  await expect(page.getByTestId("graph-card-var_47")).toBeVisible();
  // One live sample each: every card says it is collecting samples.
  const cards = page.locator('[data-testid^="graph-card-"]');
  expect(await cards.count()).toBe(48);
  await expect(page.getByTestId("graph-card-var_01").getByTestId("graph-collecting")).toHaveText(
    "Collecting samples. The first point arrives after one minute.",
  );
  const more = page.getByTestId("graphs-show-more");
  await expect(more).toHaveText("Show 48 more (2 remaining)");
  await more.click();
  expect(await cards.count()).toBe(50);
  await expect(page.getByTestId("graphs-show-more")).toHaveCount(0);
  // Changing the filter resets the paging.
  await page.getByLabel("Filter graphs").fill("var_4");
  await expect(page.getByTestId("graph-card-var_49")).toBeVisible();
  await expect(page.getByTestId("graphs-show-more")).toHaveCount(0);
});

test("no graphs endpoint: the absent notice shows and the live charts still draw", async ({ page }) => {
  await mockAdmin(page, "pagespeed_admin", {
    config: F.CONFIG_VHOST,
    stats_json: F.STATS_VHOST,
    // graphs leaf unmocked: the harness answers 404.
  });
  await openConsole(page, "pagespeed_admin", "#/graphs?counters=all");
  await expect(page.getByTestId("graphs-absent")).toBeVisible();
  // A page with live samples is never a full-page empty state: the counters
  // from the live poll draw, each marked live-only.
  await expect(page.locator('[data-testid^="graph-card-"], section[data-testid^="curated-"]').first()).toBeVisible();
  await expect(page.getByTestId("graph-live-only").first()).toBeVisible();
  // The first card collects; three live samples later it is a plot.
  await expect(page.getByRole("img").first()).toBeVisible({ timeout: 20_000 });
});

test("a failed history read: the live charts draw under one notice, never 'Loading'", async ({ page }) => {
  await mockAdmin(page, "pagespeed_admin", {
    config: F.CONFIG_VHOST,
    stats_json: F.STATS_VHOST,
    graphs: { status: 500, body: { error: "boom" } },
  });
  await openConsole(page, "pagespeed_admin", "#/graphs?counters=all");
  const notice = page.getByTestId("graphs-history-failed");
  await expect(notice).toContainText(
    "The logged history could not be read. The graphs below show only what this page has sampled.",
  );
  await expect(page.locator('[data-testid^="graph-card-"], section[data-testid^="curated-"]').first()).toBeVisible();
  await expect(page.getByText("Loading graphs")).toHaveCount(0);
  // Three live samples later the live-only cards are plots.
  await expect(page.getByRole("img").first()).toBeVisible({ timeout: 20_000 });
  // Not the "refresh failed" notice: the page's own read worked.
  await expect(page.getByTestId("refresh-notice")).toHaveCount(0);
  await notice.getByText("Technical details").click();
  await expect(notice.locator("details code")).toHaveText("HTTP 500: boom");
});

for (const [what, later] of [
  ["busy (429)", { status: 429, body: { error: "busy" } }],
  ["failed (500)", { status: 500, body: { error: "boom" } }],
] as const) {
  test(`a later history read that is ${what} keeps the history already drawn`, async ({ page }) => {
    const history = F.graphsReply(["num_flushes"]);
    const mock = await mockAdmin(page, "pagespeed_admin", {
      config: F.CONFIG_VHOST,
      stats_json: (n: number) => flushing(100 + n * 10),
      graphs: (n: number) => (n === 0 ? history : later),
    });
    await openConsole(page, "pagespeed_admin", "#/graphs?counters=all");
    const card = page.getByTestId("graph-card-num_flushes");
    await expect(card).toBeVisible();
    await expect(card.getByTestId("graph-live-only")).toHaveCount(0);
    // Refresh asks for the history again; this time it does not answer.
    await page.getByRole("button", { name: "Refresh", exact: true }).click();
    await expect.poll(() => mock.calls("graphs")).toBe(2);
    // One more live sample after the unanswered read: the page has drawn again since.
    await expect.poll(() => mock.calls("stats_json"), { timeout: 15_000 }).toBeGreaterThanOrEqual(3);
    await expect(card.getByTestId("graph-live-only")).toHaveCount(0);
    await expect(page.getByTestId("graphs-history-failed")).toHaveCount(0);
  });
}

test("a busy first history read is no answer yet: no failure notice, and the next poll asks again", async ({ page }) => {
  const history = F.graphsReply(["num_flushes"]);
  const mock = await mockAdmin(page, "pagespeed_admin", {
    config: F.CONFIG_VHOST,
    stats_json: (n: number) => flushing(100 + n * 10),
    graphs: (n: number) =>
      n === 0 ? { status: 429, body: { error: "busy" } } : history,
  });
  await openConsole(page, "pagespeed_admin", "#/graphs?counters=all");
  const card = page.getByTestId("graph-card-num_flushes");
  await expect.poll(() => mock.calls("graphs"), { timeout: 15_000 }).toBe(2);
  await expect(card.getByTestId("graph-live-only")).toHaveCount(0);
  await expect(page.getByTestId("graphs-history-failed")).toHaveCount(0);
});

test("the default charts also draw when the history read fails", async ({ page }) => {
  await mockAdmin(page, "pagespeed_admin", {
    config: F.CONFIG_VHOST,
    stats_json: F.STATS_VHOST,
    graphs: { status: 500, body: { error: "boom" } },
  });
  await openConsole(page, "pagespeed_admin", "#/graphs");
  await expect(page.getByTestId("graphs-history-failed")).toBeVisible();
  await expect(page.locator("main .loading")).toHaveCount(0);
});

test("statistics and history both failing: the page says what failed, with Try again", async ({ page }) => {
  await mockAdmin(page, "pagespeed_admin", {
    config: F.CONFIG_VHOST,
    stats_json: { status: 500, body: { error: "boom" } },
    graphs: { status: 500, body: { error: "boom" } },
  });
  await openConsole(page, "pagespeed_admin", "#/graphs");
  const error = page.getByTestId("load-error");
  await expect(error.locator(".notice-title")).toHaveText("Could not load the graphs.");
  await expect(error.getByRole("button", { name: "Try again" })).toBeVisible();
  await expect(page.getByText("Loading graphs")).toHaveCount(0);
  await expect(page.getByTestId("refresh-notice")).toHaveCount(0);
});

test("an empty log and an empty range are different sentences, and the live charts still draw", async ({ page }) => {
  await mockAdmin(page, "pagespeed_admin", {
    config: F.CONFIG_VHOST,
    stats_json: F.STATS_VHOST,
    graphs: (n) =>
      n === 0
        ? { status: 200, body: {} }
        : { status: 200, body: { timestamps: [], variables: {} } },
  });
  await openConsole(page, "pagespeed_admin", "#/graphs?counters=all");
  await expect(page.getByTestId("graphs-no-log")).toBeVisible();
  await expect(page.locator('[data-testid^="graph-card-"], section[data-testid^="curated-"]').first()).toBeVisible();
  await page.getByRole("button", { name: "Refresh", exact: true }).click();
  await expect(page.getByTestId("graphs-empty-range")).toBeVisible();
  await expect(page.locator('[data-testid^="graph-card-"], section[data-testid^="curated-"]').first()).toBeVisible();
});

test("the global console points at a per-host view when the range is empty, with live charts", async ({ page }) => {
  await mockAdmin(page, "pagespeed_global_admin", {
    config: F.CONFIG_GLOBAL,
    stats_json: F.STATS_GLOBAL,
    graphs: { status: 200, body: { timestamps: [], variables: {} } },
  });
  await openConsole(page, "pagespeed_global_admin", "#/graphs?counters=all");
  await expect(page.getByTestId("graphs-empty-range")).toBeVisible();
  await expect(page.getByTestId("graphs-global-idle")).toBeVisible();
  await expect(page.locator('[data-testid^="graph-card-"], section[data-testid^="curated-"]').first()).toBeVisible();
});

test("whole-server console, empty log, live counters: charts, the idle-log notice and the per-host link", async ({ page }) => {
  await mockAdmin(page, "pagespeed_global_admin", {
    config: F.CONFIG_GLOBAL,
    stats_json: F.STATS_GLOBAL,
    graphs: { status: 200, body: {} },
  });
  await openConsole(page, "pagespeed_global_admin", "#/graphs?counters=all");
  // The whole-server log is idle (per-vhost statistics on a module without
  // the backend fix), but the counters are not: they draw within one poll.
  await expect(page.getByTestId("graphs-no-log")).toBeVisible();
  const idle = page.getByTestId("graphs-global-idle");
  await expect(idle).toBeVisible();
  await expect(idle.getByRole("link")).toHaveAttribute("href", /pagespeed_admin/);
  await expect(page.locator('[data-testid^="graph-card-"], section[data-testid^="curated-"]').first()).toBeVisible();
});

test("before the first statistics sample the page says it is warming up", async ({ page }) => {
  await mockAdmin(page, "pagespeed_admin", {
    config: F.CONFIG_VHOST,
    // No counters at all: a reply with counters (even all-zero ones, like
    // F.STATS_EMPTY) carries samples the live tail would draw.
    stats_json: { status: 200, body: { variables: {}, timestamp_ms: 1_790_000_000_000 } },
    graphs: { status: 200, body: {} },
  });
  await openConsole(page, "pagespeed_admin", "#/graphs?counters=all");
  // Neither source has anything to draw: the only full-page empty state.
  await expect(page.getByTestId("graphs-live-warming")).toBeVisible();
  await expect(page.getByRole("img")).toHaveCount(0);
});

test("the rate default follows the reply's gauges field, and the toggle wins", async ({ page }) => {
  // Without a gauges field the module predates it: the default stays off.
  await mockAdmin(page, "pagespeed_admin", {
    config: F.CONFIG_VHOST,
    stats_json: (n: number) => flushingWithoutGauges(100 + n * 10),
    graphs: F.graphsReply(["num_flushes"]),
  });
  await openConsole(page, "pagespeed_admin", "#/graphs?counters=all");
  await expect(page.getByLabel("Show as rate per second")).not.toBeChecked();
  await expect(page.getByRole("img", { name: /^num_flushes:/ })).toBeVisible();
  await page.getByLabel("Show as rate per second").check();
  await expect(page.getByRole("img", { name: /num_flushes \(per second\)/ })).toBeVisible();
});

test("with a gauges field the rate view defaults on and the toggle turns it off", async ({ page }) => {
  await mockAdmin(page, "pagespeed_admin", {
    config: F.CONFIG_VHOST,
    stats_json: (n: number) => flushing(100 + n * 10),
    graphs: F.graphsReply(["num_flushes"]),
  });
  await openConsole(page, "pagespeed_admin", "#/graphs?counters=all");
  const toggle = page.getByLabel("Show as rate per second");
  await expect(toggle).toBeChecked();
  await expect(page.getByRole("img", { name: /num_flushes \(per second\)/ })).toBeVisible();
  await toggle.uncheck();
  // Cumulative view now: the marked title is gone and the latest value is
  // the raw counter, not a rate.
  await expect(page.getByRole("img", { name: /num_flushes \(per second\)/ })).toHaveCount(0);
  await expect(page.getByRole("img", { name: /^num_flushes:/ })).toBeVisible();
});

test("the toolbar controls are the console's, not the browser's", async ({ page }) => {
  await mockAdmin(page, "pagespeed_admin", F.allReplies());
  await openConsole(page, "pagespeed_admin", "#/graphs?counters=all");
  const range = page.getByLabel("Time range");
  await expect(range).toHaveCSS("padding", "8px 16px");
  await expect(range).toHaveCSS("border-radius", "4px");
  const search = page.getByLabel("Filter graphs");
  await expect(search).toHaveCSS("padding", "8px 16px");
  await expect(page.getByRole("button", { name: "Auto-refresh · 5 s" })).toBeVisible();
  // Behaviour is unchanged: choosing a range invalidates the poll.
  await range.selectOption("60");
  await expect(page.getByTestId("graph-card-num_flushes").or(page.getByTestId("graphs-no-log"))).toBeVisible();
});

test.describe("the default charts", () => {
  /** Module counters that move: 9 of every 10 optimizable requests served, one fetch failure per poll. */
  const moving = (n: number) => ({
    status: 200,
    body: {
      variables: {
        ipro_daemon_served: 100 + 9 * n,
        ipro_daemon_fallthrough: 50 + n,
        ipro_daemon_fallthrough_css: 10 + n,
        ipro_daemon_fallthrough_js: 0,
        ipro_daemon_fallthrough_image: 0,
        css_served_original_bytes: 2000 + 1000 * n,
        css_served_optimized_bytes: 1000 + 500 * n,
        javascript_served_original_bytes: 0,
        javascript_served_optimized_bytes: 0,
        image_served_original_bytes: 0,
        image_served_optimized_bytes: 0,
        cache_hits: 3 * n,
        cache_misses: n,
        shm_cache_hits: 5 * n,
        shm_cache_misses: 5 * n,
        num_resource_fetch_failures: n,
        num_flushes: 10 + n,
      },
      timestamp_ms: 1_790_000_000_000,
      gauges: [],
    },
  });

  /**
   * Until the third statistics read is made. A share is drawn from 20
   * requests or lookups on, and `moving` adds 10 a read: with two answers
   * there is none, and the next read is 5 s away.
   */
  const thirdRead = (mock: MockAdmin) =>
    expect.poll(() => mock.calls("stats_json"), { timeout: 25_000 }).toBeGreaterThanOrEqual(3);

  test("the key graphs, drawn once they have data; the rest wait in one empty state", async ({ page }) => {
    const mock = await mockAdmin(page, "pagespeed_admin", {
      ...F.allReplies(),
      stats_json: (n: number) => moving(n),
      graphs: { status: 200, body: {} },
    });
    await openConsole(page, "pagespeed_admin", "#/graphs");
    await expect(page.getByRole("heading", { level: 1, name: "Graphs" })).toBeVisible();
    await thirdRead(mock);
    for (const id of ["requests", "module_delivered", "optimizer_saved", "hit_rate", "http_fresh", "fetch_failures", "queue"]) {
      await expect(page.getByTestId(`curated-${id}`)).toBeVisible();
    }
    // The shared-memory cache is counted in the whole server's statistics
    // only: a per-host console neither draws it nor lists it as waiting.
    await expect(page.getByTestId("curated-shm_found")).toHaveCount(0);
    await expect(page.getByTestId("curated-reused")).toHaveCount(0);
    // The range's figure leads; the newest interval (10 requests) is too few for a share of its own.
    await expect(page.getByTestId("curated-hit_rate").getByTestId("curated-average")).toHaveText("90%");
    await expect(page.getByTestId("curated-hit_rate").getByTestId("curated-latest-line")).toHaveText(
      /^Latest \d+ s: 10 requests, too few for a share$/,
    );
    await expect(page.getByTestId("curated-hidden")).toHaveCount(0);
    // Only the curated set: a plain counter is not drawn until it is added.
    await expect(page.getByTestId("graph-card-num_flushes")).toHaveCount(0);
  });

  test("the whole-server console draws the shared-memory graph", async ({ page }) => {
    const mock = await mockAdmin(page, "pagespeed_global_admin", {
      ...F.allReplies(),
      config: F.CONFIG_GLOBAL,
      stats_json: (n: number) => moving(n),
      graphs: { status: 200, body: {} },
    });
    await openConsole(page, "pagespeed_global_admin", "#/graphs");
    await thirdRead(mock);
    await expect(page.getByTestId("curated-shm_found")).toBeVisible();
    await expect(page.getByTestId("curated-hidden")).toHaveCount(0);
  });

  test("an optimizer that does not answer: its two charts wait in the empty state", async ({ page }) => {
    const mock = await mockAdmin(page, "pagespeed_admin", {
      ...F.allReplies(),
      stats_json: (n: number) => moving(n),
      "v1/daemon/stats": F.UNREACHABLE,
      graphs: { status: 200, body: {} },
    });
    await openConsole(page, "pagespeed_admin", "#/graphs");
    await expect.poll(() => mock.calls("stats_json"), { timeout: 15_000 }).toBeGreaterThanOrEqual(2);
    const hidden = page.getByTestId("curated-hidden");
    await expect(hidden).toContainText("The optimizer's own count");
    await expect(hidden).toContainText("Optimizer jobs in progress");
    await expect(page.getByTestId("curated-requests")).toBeVisible();
  });

  test("one sample is not drawn on a time axis: the graph waits for a second one", async ({ page }) => {
    await page.clock.install();
    await mockAdmin(page, "pagespeed_admin", {
      ...F.allReplies(),
      stats_json: (n: number) => moving(n),
      graphs: { status: 404, body: { error: "not found" } },
    });
    await openConsole(page, "pagespeed_admin", "#/graphs");
    // The first answers are in; no second poll yet.
    await expect(page.getByTestId("curated-hidden")).toContainText("Optimizer jobs in progress");
    await expect(page.getByTestId("curated-queue")).toHaveCount(0);
  });

  test("the module's charts draw the statistics log's history at once", async ({ page }) => {
    await mockAdmin(page, "pagespeed_admin", {
      ...F.allReplies(),
      stats_json: (n: number) => moving(n),
      graphs: () => {
        const now = Date.now();
        return {
          status: 200,
          body: {
            timestamps: [now - 120_000, now - 60_000],
            variables: { num_resource_fetch_failures: [0, 6], ipro_daemon_served: [10, 20], ipro_daemon_fallthrough: [5, 5] },
          },
        };
      },
    });
    await openConsole(page, "pagespeed_admin", "#/graphs");
    // Two logged samples are a rate before the second live poll.
    await expect(page.getByTestId("curated-fetch_failures")).toBeVisible();
    await expect(page.getByTestId("curated-fetch_failures").getByTestId("curated-latest")).toHaveText(/\/s$/);
  });

  test("the delivered sizes are read by name: no burst where the log meets the live poll", async ({ page }) => {
    // The log's default reply carries only some counters, while the live
    // sample carries them all. Read by name, the log has every type, and the
    // seam is the real rate (here zero).
    const titles: Array<string | null> = [];
    const logged: Record<string, number[]> = {
      image_served_original_bytes: [30_000_000, 30_006_000],
      image_served_optimized_bytes: [20_000_000, 20_006_000],
      javascript_served_original_bytes: [40_000_000, 40_000_000],
      javascript_served_optimized_bytes: [30_000_000, 30_000_000],
      css_served_original_bytes: [10_000_000, 10_000_000],
      css_served_optimized_bytes: [9_000_000, 9_000_000],
      ipro_daemon_served: [100, 100],
      ipro_daemon_fallthrough: [50, 50],
    };
    const last = Object.fromEntries(Object.entries(logged).map(([n, v]) => [n, v[v.length - 1]]));
    await mockAdmin(page, "pagespeed_admin", {
      ...F.allReplies(),
      stats_json: { status: 200, body: { variables: last, timestamp_ms: 1_790_000_000_000, gauges: [] } },
      graphs: (_n, { url }) => {
        const asked = url.searchParams.get("var_titles");
        titles.push(asked);
        const names = asked === null ? ["image_served_original_bytes", "ipro_daemon_served", "ipro_daemon_fallthrough"] : asked.split(",");
        const now = Date.now();
        return {
          status: 200,
          body: {
            timestamps: [now - 20 * 60_000, now - 10 * 60_000],
            variables: Object.fromEntries(names.filter((n) => n in logged).map((n) => [n, logged[n]])),
          },
        };
      },
    });
    await openConsole(page, "pagespeed_admin", "#/graphs");
    const chart = page.getByTestId("curated-module_delivered");
    await expect(chart).toBeVisible();
    await page.getByRole("button", { name: "Auto-refresh · 5 s" }).click();
    // One live sample: "Latest" is the rate from the last logged sample to it.
    await expect(chart.getByTestId("curated-latest")).toHaveText(/^\d+(\.\d+)? B\/s$/);
    for (const name of Object.keys(logged)) expect(titles[0]).toContain(name);
  });

  test("a first visit starts on the range that holds the logged history, and says how much it holds", async ({ page }) => {
    const spans: number[] = [];
    await mockAdmin(page, "pagespeed_admin", {
      ...F.allReplies(),
      stats_json: (n: number) => moving(n),
      graphs: (_n, { url }) => {
        spans.push(Number(url.searchParams.get("end_time")) - Number(url.searchParams.get("start_time")));
        const now = Date.now();
        // Eight samples ten minutes apart: 70 minutes of history.
        const timestamps = Array.from({ length: 8 }, (_, i) => now - (7 - i) * 600_000);
        return { status: 200, body: { timestamps, variables: { ipro_daemon_served: timestamps.map((_, i) => 10 * i), ipro_daemon_fallthrough: timestamps.map(() => 5) } } };
      },
    });
    await openConsole(page, "pagespeed_admin", "#/graphs");
    await expect(page.getByLabel("Time range")).toHaveValue("360");
    await expect(page.getByTestId("graphs-held-span")).toContainText("The statistics log holds 1 h 10 min of history");
    // The first read asked for the widest range.
    expect(spans[0]).toBe(10080 * 60_000);
    // A range the history fills says nothing more.
    await page.getByLabel("Time range").selectOption("60");
    await expect(page.getByTestId("graphs-held-span")).toHaveCount(0);
  });

  test("the range is in the address: a picked range is written there and a link with one opens it", async ({ page }) => {
    const spans: number[] = [];
    await mockAdmin(page, "pagespeed_admin", {
      ...F.allReplies(),
      graphs: (_n, { url }) => {
        spans.push(Number(url.searchParams.get("end_time")) - Number(url.searchParams.get("start_time")));
        return { status: 200, body: {} };
      },
    });
    await openConsole(page, "pagespeed_admin", "#/graphs?range=60");
    await expect(page.getByLabel("Time range")).toHaveValue("60");
    // A linked range is the viewer's choice: no probe of the widest range first.
    await expect.poll(() => spans.length).toBeGreaterThan(0);
    expect(spans[0]).toBe(60 * 60_000);
    await page.getByLabel("Time range").selectOption("360");
    await expect.poll(() => page.evaluate(() => location.hash)).toBe("#/graphs?range=360");
    // A range the page does not offer is dropped from the address.
    await openConsole(page, "pagespeed_admin", "#/graphs?range=7");
    await expect(page.getByLabel("Time range")).toBeVisible();
    await expect.poll(() => page.evaluate(() => location.hash)).toBe("#/graphs");
  });

  test("the served-optimized share names its interval, and an interval without requests says so", async ({ page }) => {
    await mockAdmin(page, "pagespeed_admin", {
      ...F.allReplies(),
      // Requests stop after the second sample: the newest interval has none.
      stats_json: (n: number) => moving(Math.min(n, 1)),
      graphs: { status: 200, body: {} },
    });
    await openConsole(page, "pagespeed_admin", "#/graphs");
    const card = page.getByTestId("curated-hit_rate");
    await expect(card).toBeVisible({ timeout: 15_000 });
    await expect(card.getByTestId("curated-latest-line")).toContainText("Latest");
    await expect(card.getByTestId("curated-latest")).toHaveText("no requests", { timeout: 15_000 });
  });

  test("a pinned counter the log does not record is live-only, not a line of gaps", async ({ page }) => {
    await mockAdmin(page, "pagespeed_admin", {
      ...F.allReplies(),
      stats_json: (n: number) => moving(n),
      // Asked by name, the module answers nulls for a counter its log does not record.
      graphs: (_n, { url }) => {
        const now = Date.now();
        const names = (url.searchParams.get("var_titles") ?? "").split(",").filter((x) => x !== "");
        return { status: 200, body: { timestamps: [now - 120_000, now - 60_000], variables: Object.fromEntries(names.map((x) => [x, [null, null]])) } };
      },
    });
    await openConsole(page, "pagespeed_admin", "#/graphs?counters=num_flushes");
    const card = page.getByTestId("graph-card-num_flushes");
    await expect(card).toBeVisible({ timeout: 15_000 });
    await expect(card.getByTestId("graph-live-only")).toHaveText(LIVE_ONLY_NAME);
  });

  test("add a counter pins it next to the curated charts, and the address keeps it", async ({ page }) => {
    await mockAdmin(page, "pagespeed_admin", { ...F.allReplies(), stats_json: (n: number) => moving(n) });
    await openConsole(page, "pagespeed_admin", "#/graphs");
    await page.getByLabel("Add a counter").fill("num_fl");
    await page.getByTestId("graphs-add").getByRole("button", { name: "Add num_flushes" }).click();
    await expect(page.getByTestId("graph-card-num_flushes")).toBeVisible();
    await expect(page).toHaveURL(/#\/graphs\?counters=num_flushes$/);
    // The button is as wide as its word, not as the card.
    const remove = page.getByRole("button", { name: "Remove num_flushes" });
    expect((await remove.boundingBox())!.width).toBeLessThan(140);
    await remove.click();
    await expect(page.getByTestId("graph-card-num_flushes")).toHaveCount(0);
    await expect(page).toHaveURL(/#\/graphs$/);
  });

  test("a link with pinned counters shows them; a name outside the grammar is ignored", async ({ page }) => {
    const errors: string[] = [];
    page.on("pageerror", (e) => errors.push(e.message));
    await mockAdmin(page, "pagespeed_admin", { ...F.allReplies(), stats_json: (n: number) => moving(n) });
    await openConsole(page, "pagespeed_admin", "#/graphs?counters=num_flushes,bogus%3Cb%3E");
    await expect(page.getByTestId("graph-card-num_flushes")).toBeVisible();
    // Only the pinned counter joins the default charts: a counter the link
    // does not name gets no card of its own.
    await expect(page.getByTestId("graph-card-num_resource_fetch_failures")).toHaveCount(0);
    await expect(page.locator("main b")).toHaveCount(0);
    expect(errors).toEqual([]);
  });

  test("every counter is one link away, and back", async ({ page }) => {
    await mockAdmin(page, "pagespeed_admin", { ...F.allReplies(), stats_json: (n: number) => moving(n) });
    await openConsole(page, "pagespeed_admin", "#/graphs");
    await page.getByTestId("graphs-show-all").click();
    await expect(page).toHaveURL(/#\/graphs\?counters=all$/);
    await expect(page.getByLabel("Filter graphs")).toBeVisible();
    await expect(page.getByTestId("graph-card-num_flushes")).toBeVisible();
    await page.getByTestId("graphs-show-default").click();
    await expect(page).toHaveURL(/#\/graphs$/);
    await expect(page.getByLabel("Add a counter")).toBeVisible();
  });

  test("with a lens, the optimizer savings chart names and follows that host", async ({ page }) => {
    await mockAdmin(page, "pagespeed_global_admin", {
      ...F.allReplies(),
      config: F.CONFIG_GLOBAL,
      stats_json: (n: number) => moving(n),
      "v1/daemon/stats": F.OPT_STATS_PAGE,
    });
    await openConsole(page, "pagespeed_global_admin", "#/graphs?lens=www.example.com");
    await expect(page.getByTestId("curated-lens-note")).toContainText("www.example.com");
    await expect(page.getByRole("heading", { name: "The optimizer's own count for www.example.com" })).toBeVisible({ timeout: 15_000 });
    await expect(page.getByTestId("lens-note")).toHaveCount(0);
  });

  test("a per-host console: the optimizer savings chart names the host it follows", async ({ page }) => {
    await mockAdmin(page, "pagespeed_admin", {
      ...F.allReplies(),
      config: F.CONFIG_VHOST_STATIC,
      stats_json: (n: number) => moving(n),
      "v1/daemon/stats": F.OPT_STATS_PAGE,
    });
    await openConsole(page, "pagespeed_admin", "#/graphs");
    await expect(page.getByRole("heading", { name: "The optimizer's own count for static.example.com" })).toBeVisible({ timeout: 15_000 });
    await expect(page.getByTestId("host-lens")).toHaveCount(0);
  });

  test("a per-host console: the optimizer savings chart follows the site the module gives", async ({ page }) => {
    // Opened as www.example.test; the module narrows the answer for example.test.
    await mockAdmin(page, "pagespeed_admin", {
      ...F.allReplies(),
      config: F.CONFIG_VHOST,
      stats_json: (n: number) => moving(n),
      "v1/daemon/stats": F.OPT_STATS_SITE_ROW,
    });
    await openConsole(page, "pagespeed_admin", "#/graphs");
    await expect(page.getByRole("heading", { name: "The optimizer's own count for example.test" })).toBeVisible({ timeout: 15_000 });
    await expect(page.getByTestId("curated-whole-server-note")).toHaveCount(0);
  });

  test("a per-host console without a usable site: the optimizer savings chart says it covers the whole server", async ({ page }) => {
    await mockAdmin(page, "pagespeed_admin", {
      ...F.allReplies(),
      config: F.CONFIG_VHOST,
      stats_json: (n: number) => moving(n),
      "v1/daemon/stats": F.OPT_STATS_SITE_NONE,
    });
    await openConsole(page, "pagespeed_admin", "#/graphs");
    await expect(page.getByRole("heading", { name: "The optimizer's own count", exact: true })).toBeVisible({ timeout: 15_000 });
    await expect(page.getByTestId("curated-optimizer_saved")).not.toContainText("www.example.test");
    await expect(page.getByTestId("curated-whole-server-note")).toHaveText("The optimizer savings graph covers the whole server.");
  });

  test("the whole-server console's optimizer savings chart carries no whole-server note", async ({ page }) => {
    await mockAdmin(page, "pagespeed_global_admin", {
      ...F.allReplies(),
      config: F.CONFIG_GLOBAL,
      stats_json: (n: number) => moving(n),
      "v1/daemon/stats": F.OPT_STATS_PAGE,
    });
    await openConsole(page, "pagespeed_global_admin", "#/graphs");
    await expect(page.getByRole("heading", { name: "The optimizer's own count", exact: true })).toBeVisible({ timeout: 15_000 });
    await expect(page.getByTestId("curated-whole-server-note")).toHaveCount(0);
  });

  test("a lens change mid-session: the optimizer savings series restarts under the new host", async ({ page }) => {
    // The fixture's figures never move, so every honest rate is zero; the
    // whole server's saving (400 kB) minus www.example.com's (0) over one
    // poll would read as a rate in kB/s if a sample pair spanned the change.
    await page.clock.install();
    const mock = await mockAdmin(page, "pagespeed_global_admin", {
      ...F.allReplies(),
      config: F.CONFIG_GLOBAL,
      stats_json: (n: number) => moving(n),
      "v1/daemon/stats": F.OPT_STATS_PAGE,
    });
    await openConsole(page, "pagespeed_global_admin", "#/graphs?lens=www.example.com");
    const chart = page.getByTestId("curated-optimizer_saved");
    // One more statistics read, answered and drawn.
    const poll = async () => {
      const before = mock.calls("stats_json");
      await expect
        .poll(async () => {
          await page.clock.runFor(1_000);
          return mock.calls("stats_json");
        })
        .toBeGreaterThan(before);
      await page.waitForTimeout(150);
    };
    await poll();
    await poll();
    await expect(chart.getByRole("heading", { name: "The optimizer's own count for www.example.com" })).toBeVisible();
    await expect(chart.getByTestId("curated-latest")).toHaveText("0 B/s");

    await page.getByTestId("host-lens").getByRole("combobox", { name: "Host" }).selectOption("");
    // The host's history is not drawn under the whole server's title.
    await expect(page.getByTestId("curated-hidden")).toContainText("The optimizer's own count");
    await expect(chart).toHaveCount(0);
    // One sample for the whole server: still no rate, never a spike.
    await poll();
    await expect(chart).toHaveCount(0);
    // The second whole-server sample starts the series again.
    await poll();
    await expect(chart.getByRole("heading", { name: "The optimizer's own count", exact: true })).toBeVisible();
    await expect(chart.getByTestId("curated-latest")).toHaveText("0 B/s");
  });

  for (const [name, viewport] of [
    ["desktop", { width: 1280, height: 900 }],
    ["phone", { width: 390, height: 844 }],
  ] as const) {
    test(`${name}: the module savings chart's value axis shows its numbers in full`, async ({ page }) => {
      await page.setViewportSize(viewport);
      // About 10 KB saved per second on delivery: KB/s labels.
      const fast = (n: number) => {
        const r = moving(n);
        r.body.variables.css_served_original_bytes = 2000 + 60_000 * n;
        r.body.variables.css_served_optimized_bytes = 1000 + 10_000 * n;
        return r;
      };
      const mock = await mockAdmin(page, "pagespeed_admin", {
        ...F.allReplies(),
        stats_json: (n: number) => fast(n),
        graphs: { status: 200, body: {} },
      });
      await openConsole(page, "pagespeed_admin", "#/graphs");
      await expect.poll(() => mock.calls("stats_json"), { timeout: 15_000 }).toBeGreaterThanOrEqual(2);
      const fit = await valueAxisFit(page.getByTestId("curated-module_delivered"));
      // The unit is printed once, above the axis; the labels are numbers.
      expect(fit.labels.every((s) => /^\d+(\.\d+)?$/.test(s))).toBe(true);
      await expect(page.getByTestId("curated-module_delivered").getByTestId("chart-unit")).toHaveText("KB/s");
      expect(fit.plotLeft).toBeGreaterThanOrEqual(Math.ceil(fit.widest));
      expect(fit.plotLeft).toBeGreaterThanOrEqual(fit.widest + LABEL_INSET);
    });

    test(`${name}: a unit-less chart keeps its value axis wide enough`, async ({ page }) => {
      await page.setViewportSize(viewport);
      const mock = await mockAdmin(page, "pagespeed_admin", {
        ...F.allReplies(),
        stats_json: (n: number) => moving(n),
        graphs: { status: 200, body: {} },
      });
      await openConsole(page, "pagespeed_admin", "#/graphs");
      await thirdRead(mock);
      const fit = await valueAxisFit(page.getByTestId("curated-hit_rate"));
      expect(fit.plotLeft).toBeGreaterThanOrEqual(Math.ceil(fit.widest));
      expect(fit.plotLeft).toBeGreaterThanOrEqual(fit.widest + LABEL_INSET);
    });
  }

  test("phone: the default charts do not scroll the page sideways", async ({ page }) => {
    await page.setViewportSize({ width: 390, height: 844 });
    const mock = await mockAdmin(page, "pagespeed_admin", { ...F.allReplies(), stats_json: (n: number) => moving(n) });
    await openConsole(page, "pagespeed_admin", "#/graphs");
    await expect.poll(() => mock.calls("stats_json"), { timeout: 15_000 }).toBeGreaterThanOrEqual(2);
    await expect(page.getByTestId("curated-requests")).toBeVisible();
    expect(
      await page.evaluate(() => document.scrollingElement!.scrollWidth <= document.scrollingElement!.clientWidth + 1),
    ).toBe(true);
  });
});

test("the dash pattern follows the pixel ratio after a zoom", async ({ page }) => {
  await mockAdmin(page, "pagespeed_admin", {
    config: F.CONFIG_VHOST,
    stats_json: (n: number) => flushing(100 + n * 10),
    graphs: F.graphsReply(["num_flushes", "cache_hits"]),
  });
  await openConsole(page, "pagespeed_admin", "#/graphs?counters=all");
  const chart = page.getByTestId("graph-card-num_flushes").locator(".ts-chart");
  await expect(chart).toHaveAttribute("data-dash-ratio", "1");
  const session = await page.context().newCDPSession(page);
  await session.send("Emulation.setDeviceMetricsOverride", { width: 1280, height: 800, deviceScaleFactor: 2, mobile: false });
  await expect(chart).toHaveAttribute("data-dash-ratio", "2");
  await session.send("Emulation.setDeviceMetricsOverride", { width: 1280, height: 800, deviceScaleFactor: 1.5, mobile: false });
  await expect(chart).toHaveAttribute("data-dash-ratio", "1.5");
});

test("under forced colours the grid is dotted, in the normal palette it is solid", async ({ page }) => {
  await mockAdmin(page, "pagespeed_admin", {
    config: F.CONFIG_VHOST,
    stats_json: (n: number) => flushing(100 + n * 10),
    graphs: F.graphsReply(["num_flushes", "cache_hits"]),
  });
  await openConsole(page, "pagespeed_admin", "#/graphs?counters=all");
  const chart = page.getByTestId("graph-card-num_flushes").locator(".ts-chart");
  await expect(chart).toHaveAttribute("data-grid-dash", "[]");
  await page.emulateMedia({ forcedColors: "active" });
  await expect(chart).not.toHaveAttribute("data-grid-dash", "[]");
});

test("a rate graph starts at zero and marks a web server restart", async ({ page }) => {
  await mockAdmin(page, "pagespeed_admin", {
    config: F.CONFIG_VHOST,
    stats_json: flushing(30),
    graphs: () => {
      const now = Date.now();
      // The counter went down between the third and fourth sample: a restart.
      const timestamps = [5, 4, 3, 2, 1].map((m) => now - m * 60_000);
      return { status: 200, body: { timestamps, variables: { num_flushes: [100, 160, 220, 10, 25] } } };
    },
  });
  await openConsole(page, "pagespeed_admin", "#/graphs?counters=all");
  const card = page.getByTestId("graph-card-num_flushes");
  expect(await valueAxisMin(card)).toBe(0);
  expect(await restartMarkers(card)).toBeGreaterThanOrEqual(1);
  await expect(card.getByTestId("chart-unit")).toHaveText("per second");
  // The ranges reach a week and everything the log holds.
  await expect(page.getByLabel("Time range").locator("option")).toContainText(["Last 7 days", "All recorded"]);
});

/** The statistics log's six samples ten minutes apart, ending ten minutes ago. */
function sixSamples(variables: Record<string, number[]>) {
  return () => {
    const now = Date.now();
    const timestamps = [6, 5, 4, 3, 2, 1].map((m) => now - m * 10 * 60_000);
    return { status: 200, body: { timestamps, variables } };
  };
}

test("a restart label near the plot's right edge is drawn on the line's left, inside the plot", async ({ page }) => {
  await page.setViewportSize({ width: 1440, height: 900 });
  // An hour of samples a minute apart; the web server restarts early on and two minutes before the end.
  const served: number[] = [];
  let v = 0;
  for (let i = 0; i < 60; i++) {
    v = i === 5 || i === 58 ? 1 : v + 30;
    served.push(v);
  }
  await mockAdmin(page, "pagespeed_admin", {
    ...F.allReplies(),
    graphs: () => {
      const now = Date.now();
      const timestamps = served.map((_, i) => now - (60 - i) * 60_000);
      return { status: 200, body: { timestamps, variables: { ipro_daemon_served: served, ipro_daemon_fallthrough: served.map(() => 0) } } };
    },
  });
  await openConsole(page, "pagespeed_admin", "#/graphs");
  const container = page.getByTestId("curated-requests").locator(".ts-chart");
  await expect(container).toHaveAttribute("data-marker-labels", '["restart or reload","restart or reload"]', { timeout: 15_000 });
  await expect(container).toHaveAttribute("data-marker-sides", '["right","left"]');
});

test("restarts close together are one marker with a count, and the average is named in the head, not on the line", async ({ page }) => {
  await page.setViewportSize({ width: 1440, height: 900 });
  // An hour of samples a minute apart; the web server restarts twice, a minute apart, near the end.
  const served: number[] = [];
  let v = 0;
  for (let i = 0; i < 60; i++) {
    v = i === 50 ? 3 : i === 51 ? 1 : v + 30;
    served.push(v);
  }
  await mockAdmin(page, "pagespeed_admin", {
    ...F.allReplies(),
    graphs: () => {
      const now = Date.now();
      const timestamps = served.map((_, i) => now - (60 - i) * 60_000);
      return { status: 200, body: { timestamps, variables: { ipro_daemon_served: served, ipro_daemon_fallthrough: served.map(() => 0) } } };
    },
  });
  await openConsole(page, "pagespeed_admin", "#/graphs");
  const card = page.getByTestId("curated-requests");
  const container = card.locator(".ts-chart");
  await expect(container).toHaveAttribute("data-marker-labels", /restart/, { timeout: 15_000 });
  const labels = JSON.parse((await container.getAttribute("data-marker-labels")) ?? "[]") as string[];
  expect(labels.length).toBeLessThanOrEqual(2);
  for (const l of labels) expect(l).toMatch(/^(restart or reload|\d+ restarts or reloads)$/);
  expect(labels.some((l) => /^[23] restarts or reloads$/.test(l))).toBe(true);
  // The range's average is in the card's head; the dashed line carries no text over the data.
  await expect(card.getByTestId("curated-average")).toBeVisible();
  await expect(container).toHaveAttribute("data-reference-on-line", "false");
  // The text alternative still names each restart.
  await expect(card.getByRole("img", { name: /\d web server restarts or reloads/ })).toBeVisible();
});

test("a tiny average byte rate reads under 0.01 B/s, in the card and in the chart's text alternative", async ({ page }) => {
  await mockAdmin(page, "pagespeed_admin", {
    ...F.allReplies(),
    graphs: () => {
      const now = Date.now();
      const steps = Array.from({ length: 61 }, (_, i) => i);
      // 12 bytes saved in ten hours.
      const flat = steps.map(() => 0);
      const variables = {
        image_served_original_bytes: steps.map((i) => (i < 30 ? 100 : 200)), image_served_optimized_bytes: steps.map((i) => (i < 30 ? 90 : 178)),
        css_served_original_bytes: flat, css_served_optimized_bytes: flat, javascript_served_original_bytes: flat, javascript_served_optimized_bytes: flat,
      };
      return { status: 200, body: { timestamps: steps.map((i) => now - (60 - i) * 600_000), variables } };
    },
  });
  await openConsole(page, "pagespeed_admin", "#/graphs");
  const card = page.getByTestId("curated-module_delivered");
  await expect(card.getByTestId("curated-average")).toHaveText("under 0.01 B/s");
  await expect(card.getByRole("img", { name: /average over the range under 0\.01 B\/s/ })).toBeVisible();
});

test("many restarts: their labels sit above the plot, never over the lines or over each other", async ({ page }) => {
  await page.setViewportSize({ width: 1440, height: 900 });
  // An hour of samples a minute apart; the web server restarts in pairs, a few minutes apart.
  const restarts = new Set([10, 11, 15, 16, 20, 21, 40, 52]);
  const served: number[] = [];
  let v = 0;
  for (let i = 0; i < 60; i++) {
    v = restarts.has(i) ? 1 : v + 30;
    served.push(v);
  }
  await mockAdmin(page, "pagespeed_admin", {
    ...F.allReplies(),
    graphs: () => {
      const now = Date.now();
      const timestamps = served.map((_, i) => now - (60 - i) * 60_000);
      return { status: 200, body: { timestamps, variables: { ipro_daemon_served: served, ipro_daemon_fallthrough: served.map(() => 0) } } };
    },
  });
  await openConsole(page, "pagespeed_admin", "#/graphs");
  const container = page.getByTestId("curated-requests").locator(".ts-chart");
  await expect(container).toHaveAttribute("data-marker-boxes", /\d/, { timeout: 15_000 });
  const boxes = JSON.parse((await container.getAttribute("data-marker-boxes")) ?? "[]") as Array<[number, number]>;
  for (let i = 1; i < boxes.length; i++) expect(boxes[i][0]).toBeGreaterThanOrEqual(boxes[i - 1][1]);
  // Every restart is still counted in the labels.
  const labels = JSON.parse((await container.getAttribute("data-marker-labels")) ?? "[]") as string[];
  expect(labels.reduce((n, l) => n + (l === "restart or reload" ? 1 : Number(l.split(" ")[0])), 0)).toBe(Number(await container.getAttribute("data-markers")));
  // The plot starts below the labels' room: uPlot's plot area is inset from the top of its canvas.
  const inset = await container.evaluate((el) => {
    const over = el.querySelector(".u-over") as HTMLElement | null;
    const canvas = el.querySelector("canvas") as HTMLElement | null;
    return over && canvas ? over.getBoundingClientRect().top - canvas.getBoundingClientRect().top : -1;
  });
  expect(inset).toBeGreaterThanOrEqual(14);
});

test("a rate's average under 0.01 a second reads 'under 0.01/s', not a string of decimals", async ({ page }) => {
  // An hour of samples a minute apart: 5 resources the module could not use in all, about 0.0014 a second.
  const failures = Array.from({ length: 60 }, (_, i) => Math.min(5, Math.floor(i / 10)));
  await mockAdmin(page, "pagespeed_admin", {
    ...F.allReplies(),
    graphs: () => {
      const now = Date.now();
      const timestamps = failures.map((_, i) => now - (60 - i) * 60_000);
      return { status: 200, body: { timestamps, variables: { num_resource_fetch_failures: failures } } };
    },
  });
  await openConsole(page, "pagespeed_admin", "#/graphs");
  await expect(page.getByTestId("curated-fetch_failures").getByTestId("curated-average")).toHaveText("under 0.01/s", { timeout: 15_000 });
});

test("a share over a handful of lookups is a gap, never a swing between 0 and 100%", async ({ page }) => {
  await mockAdmin(page, "pagespeed_admin", {
    ...F.allReplies(),
    stats_json: { status: 200, body: { variables: { cache_hits: 5, cache_misses: 0 }, timestamp_ms: 1_790_000_000_000, gauges: [] } },
    // One lookup, found, every ten minutes: five in the hour.
    graphs: sixSamples({ cache_hits: [0, 1, 2, 3, 4, 5], cache_misses: [0, 0, 0, 0, 0, 0] }),
  });
  await openConsole(page, "pagespeed_admin", "#/graphs");
  const fresh = page.getByTestId("curated-http_fresh");
  await expect(fresh.getByTestId("graph-quiet")).toHaveText("Too few lookups in this range for a share: a point needs at least 20 within an hour.");
  await expect(fresh.getByRole("img")).toHaveCount(0);
});

test("a key graph draws its range average, breaks at a restart and marks the newest value", async ({ page }) => {
  await mockAdmin(page, "pagespeed_admin", {
    ...F.allReplies(),
    stats_json: { status: 200, body: { variables: { cache_hits: 30, cache_misses: 2 }, timestamp_ms: 1_790_000_000_000, gauges: [] } },
    // 9 of 10, then 50 of 100 found; then the web server restarts; the live
    // sample adds 5 of 6.
    graphs: sixSamples({ cache_hits: [0, 9, 59, 5, 15, 25], cache_misses: [0, 1, 51, 1, 1, 1] }),
  });
  await openConsole(page, "pagespeed_admin", "#/graphs");
  const card = page.getByTestId("curated-http_fresh");
  const drawing = await chartDrawing(card);
  // All found over all looked up across the range, the restart's interval
  // left out: (9 + 50 + 10 + 10 + 5) of (10 + 100 + 10 + 10 + 6) is 62%. The
  // mean of the intervals would be 79%.
  expect(drawing.reference).toBe("average 62%");
  expect(drawing.markers).toBe(1);
  expect(drawing.gapAtRestart).toBe(true);
  // The newest interval counted 6 lookups: too few for a share, so no figure and no dot.
  expect(drawing.latestDot).toBe("");
  await expect(card.getByTestId("curated-average")).toHaveText("62%");
  await expect(card.getByTestId("curated-latest")).toHaveText("6 lookups, too few for a share");
  // The text alternative names the average and the restart, not only the line.
  await expect(card.getByRole("img", { name: /average over the range 62%, \d+ points, 1 web server restart or reload at \d\d:\d\d$/ })).toBeVisible();
  await expect(page.getByTestId("graphs-legend")).toContainText("average over the range");
  await expect(page.getByTestId("graphs-legend")).toContainText("web server restart or configuration reload: counters start again, the line breaks");
  // No graph is titled as a pooled hit rate.
  await expect(page.getByRole("heading", { name: /HTTP cache hit rate|Memory cache hit rate/ })).toHaveCount(0);
});

test("a thin newest interval with nothing in the hour before reads its count, not a dash", async ({ page }) => {
  // 100 lookups early on, then more than an hour without any; the live sample adds 3.
  const hits = [0, 60, 60, 60, 60, 60, 60, 60, 60];
  const misses = [0, 40, 40, 40, 40, 40, 40, 40, 40];
  await mockAdmin(page, "pagespeed_admin", {
    ...F.allReplies(),
    stats_json: { status: 200, body: { variables: { cache_hits: 62, cache_misses: 41 }, timestamp_ms: 1_790_000_000_000, gauges: [] } },
    graphs: () => {
      const now = Date.now();
      const timestamps = hits.map((_, i) => now - (hits.length - i) * 10 * 60_000);
      return { status: 200, body: { timestamps, variables: { cache_hits: hits, cache_misses: misses } } };
    },
  });
  await openConsole(page, "pagespeed_admin", "#/graphs");
  const card = page.getByTestId("curated-http_fresh");
  await expect(card.getByTestId("curated-average")).toBeVisible();
  await expect(card.getByTestId("curated-latest")).toHaveText("3 lookups, too few for a share");
});

test("when the newest interval of a share turns idle, the dot and its figure go", async ({ page }) => {
  await mockAdmin(page, "pagespeed_admin", {
    ...F.allReplies(),
    // The first live sample adds 5 of 6 lookups; every later one adds none.
    stats_json: { status: 200, body: { variables: { cache_hits: 30, cache_misses: 2 }, timestamp_ms: 1_790_000_000_000, gauges: [] } },
    graphs: sixSamples({ cache_hits: [0, 9, 59, 5, 15, 25], cache_misses: [0, 1, 51, 1, 1, 1] }),
  });
  await openConsole(page, "pagespeed_admin", "#/graphs");
  const card = page.getByTestId("curated-http_fresh");
  await expect(card.getByTestId("curated-latest")).toHaveText("no lookups", { timeout: 20_000 });
  await expect(card.locator(".ts-chart")).not.toHaveAttribute("data-latest-dot");
  // One rule for the head, the dot and the text alternative.
  await expect(card.getByRole("img", { name: /^Rewritten files and their inputs: found fresh: latest no lookups, average/ })).toBeVisible();
  expect((await chartDrawing(card)).reference).toMatch(/^average \d+%$/);
});

test("samples decide whether a key graph draws; each graph marks its own restarts; a signed saving reaches below 0", async ({ page }) => {
  const last = {
    cache_hits: 30, cache_misses: 4,
    ipro_daemon_served: 10, ipro_daemon_fallthrough: 5, ipro_daemon_fallthrough_css: 1, ipro_daemon_fallthrough_js: 1, ipro_daemon_fallthrough_image: 1,
    num_resource_fetch_failures: 1,
    css_served_original_bytes: 5_000_000, css_served_optimized_bytes: 7_500_000,
    javascript_served_original_bytes: 0, javascript_served_optimized_bytes: 0,
    image_served_original_bytes: 0, image_served_optimized_bytes: 0,
  };
  const flat = (v: number) => [v, v, v, v, v, v];
  await mockAdmin(page, "pagespeed_admin", {
    ...F.allReplies(),
    // The live samples repeat the log's newest values: every live interval is idle.
    stats_json: { status: 200, body: { variables: last, timestamp_ms: 1_790_000_000_000, gauges: [] } },
    graphs: sixSamples({
      // Found fresh: lookups (enough for a share) in one interval of five.
      cache_hits: [5, 5, 5, 30, 30, 30],
      cache_misses: flat(4),
      // Served optimized: no requests at all in the range.
      ipro_daemon_served: flat(10),
      ipro_daemon_fallthrough: flat(5),
      ipro_daemon_fallthrough_css: flat(1),
      ipro_daemon_fallthrough_js: flat(1),
      ipro_daemon_fallthrough_image: flat(1),
      // The fetch failure counter went down once: its graph's restart, no other's.
      num_resource_fetch_failures: [3, 4, 5, 0, 1, 1],
      // More bytes sent than the originals: a negative saving.
      css_served_original_bytes: [0, 1, 2, 3, 4, 5].map((x) => x * 1_000_000),
      css_served_optimized_bytes: [0, 1, 2, 3, 4, 5].map((x) => x * 1_500_000),
      javascript_served_original_bytes: flat(0),
      javascript_served_optimized_bytes: flat(0),
      image_served_original_bytes: flat(0),
      image_served_optimized_bytes: flat(0),
    }),
  });
  await openConsole(page, "pagespeed_admin", "#/graphs");
  // Many samples, one interval with lookups: a plot, not "Collecting samples".
  const fresh = page.getByTestId("curated-http_fresh");
  await expect(fresh.getByRole("img")).toBeVisible();
  await expect(fresh.getByTestId("graph-collecting")).toHaveCount(0);
  expect(await restartMarkers(fresh)).toBe(0);
  // A cache share counts lookups, not requests.
  await expect(fresh.getByTestId("curated-latest")).toHaveText("no lookups");
  // Many samples, no interval with requests: it says so.
  const served = page.getByTestId("curated-hit_rate");
  await expect(served.getByTestId("graph-quiet")).toHaveText("No requests in this range.");
  await expect(served.getByTestId("graph-collecting")).toHaveCount(0);
  await expect(served.getByTestId("curated-latest")).toHaveText("No requests");
  const failures = page.getByTestId("curated-fetch_failures");
  expect(await restartMarkers(failures)).toBe(1);
  expect((await chartDrawing(failures)).gapAtRestart).toBe(true);
  const saved = page.getByTestId("curated-module_delivered");
  expect((await chartDrawing(saved)).reference).toMatch(/^average −\d/);
  expect(await valueAxisMin(saved)).toBeLessThan(0);
});

test("a log of several days dates the axis and the held note", async ({ page }) => {
  // Three days of hourly samples ending an hour ago; the web server restarted 40 hours before the end.
  const n = 72;
  const ramp = (per: number) => Array.from({ length: n }, (_, i) => (i < 32 ? i : i - 32) * per);
  await mockAdmin(page, "pagespeed_admin", {
    ...F.allReplies(),
    stats_json: { status: 200, body: { variables: { ipro_daemon_served: 39 * 100, ipro_daemon_fallthrough: 39 * 10 }, timestamp_ms: 1_790_000_000_000, gauges: [] } },
    graphs: () => {
      const now = Date.now();
      const timestamps = Array.from({ length: n }, (_, i) => now - (n - i) * 3_600_000);
      return { status: 200, body: { timestamps, variables: { ipro_daemon_served: ramp(100), ipro_daemon_fallthrough: ramp(10) } } };
    },
  });
  await openConsole(page, "pagespeed_admin", "#/graphs");
  // The default range holds the whole log: a week.
  await expect(page.getByLabel("Time range")).toHaveValue("10080");
  await expect(page.getByTestId("graphs-held-span")).toHaveText(/, since [A-Z][a-z]{2} \d{1,2} \d\d:\d\d:\d\d\.$/);
  const card = page.getByTestId("curated-requests");
  const chart = card.locator(".ts-chart");
  await expect(chart).toHaveAttribute("data-time-labels", /[A-Z][a-z]{2} \d/);
  const labels = (JSON.parse((await chart.getAttribute("data-time-labels")) ?? "[]") as string[]).filter((l) => l !== "");
  expect(labels.length).toBeGreaterThan(0);
  for (const label of labels) expect(label).toMatch(/^[A-Z][a-z]{2} \d{1,2}( \d\d:\d\d)?$/);
  await expect(card.getByRole("img", { name: /1 web server restart or reload at [A-Z][a-z]{2} \d{1,2} \d\d:\d\d$/ })).toBeVisible();
});

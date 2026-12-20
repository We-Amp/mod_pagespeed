// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.

import { expect, test, type Page } from "@playwright/test";
import { LABEL_INSET, valueAxisFit } from "./support/chart-axis";
import { widenText } from "./support/layout";
import { mockAdmin, NETWORK_ERROR, openConsole, type Reply } from "./support/mock-admin";
import * as F from "./support/fixtures";
import {
  DAEMON_STATS,
  DAEMON_STATS_EMPTY,
  DAEMON_STATS_MALFORMED,
  DAEMON_STATS_REGRESSION,
  HEALTH_BELOW_FLOOR,
  HEALTH_OK,
  NOT_CONFIGURED,
  STATS_EMPTY,
  STATS_GLOBAL,
  STATS_VHOST,
  statsWithSavings,
  UNREACHABLE,
} from "./support/fixtures";

test.use({ locale: "en-US", timezoneId: "UTC" });

/** Opens "How these figures are counted", closed by default. */
async function openCounted(page: Page): Promise<void> {
  await page.getByTestId("savings-counted").locator("summary").click();
}

const HEALTHY = {
  stats_json: STATS_GLOBAL,
  "v1/daemon/health": HEALTH_OK,
  "v1/daemon/stats": DAEMON_STATS,
} as const;

test("shows module and optimizer savings on the global console", async ({ page }) => {
  await mockAdmin(page, "pagespeed_global_admin", HEALTHY);
  await openConsole(page, "pagespeed_global_admin", "#/savings");
  // The rewrite-time figures are a work counter: under "How these figures are counted", closed at first.
  await expect(page.getByTestId("savings-counted")).not.toHaveAttribute("open", /.*/);
  await expect(page.getByTestId("savings-module-table")).toBeHidden();
  await openCounted(page);

  await expect(page.getByTestId("savings-module-total")).toContainText("12.3 MB");
  await expect(page.getByTestId("savings-module-total")).toContainText("47% of 26.4 MB");

  const table = page.getByTestId("savings-module-table");
  await expect(table.getByRole("row", { name: /CSS/ })).toContainText("488 KB");
  await expect(table.getByRole("row", { name: /JavaScript/ })).toContainText("11.5 MB");
  await expect(table.getByRole("row", { name: /Images/ })).toContainText("296 KB");
  await expect(table.getByRole("row", { name: /Images/ })).toContainText("27%");

  // Where requests were answered from: this module predates the per-type
  // counters, so the rows and the share are over requests of every type, labelled as such.
  const files = page.getByTestId("files-answered");
  await expect(files.getByRole("heading", { level: 2 })).toHaveText("Where requests were answered from");
  await expect(files.getByTestId("savings-hit-rate")).toHaveText("Served optimized: 26% of requests of every type");
  await expect(files.getByTestId("files-answered-optimized")).toContainText("3,122");
  await expect(files.getByTestId("files-answered-total")).toHaveText("12,006");

  await expect(page.getByTestId("savings-optimizer-total")).toContainText("3% smaller");
  await expect(page.getByTestId("savings-optimizer-total")).toContainText("673 KB of 21.4 MB");
  await expect(page.getByTestId("savings-optimizer-not-served")).toContainText("HTML, JavaScript");
  // The two sources are labelled for what they are, never summed.
  await expect(page.getByTestId("savings-module-card")).toContainText("Rewrite-time savings");
  await expect(page.getByTestId("savings-optimizer-card")).toContainText("Counted by the optimizer");
});

test("shows the vhost's own figures on a per-vhost console", async ({ page }) => {
  await mockAdmin(page, "pagespeed_admin", {
    stats_json: STATS_VHOST,
    "v1/daemon/health": HEALTH_OK,
    "v1/daemon/stats": DAEMON_STATS,
  });
  await openConsole(page, "pagespeed_admin", "#/savings");
  await expect(page.getByTestId("savings-scope")).toContainText("This host");
  await expect(page.getByTestId("savings-module-total")).toContainText("281 KB");
  await expect(page.getByTestId("savings-module-total")).toContainText("19% of 1.46 MB");
  // 7 of 1651 in-place requests reads as "under 1%", never a bare "0%".
  await expect(page.getByTestId("savings-hit-rate")).toContainText("under 1%");
});

test("keeps the module figures when the optimizer is unreachable", async ({ page }) => {
  await mockAdmin(page, "pagespeed_global_admin", {
    stats_json: STATS_GLOBAL,
    "v1/daemon/health": UNREACHABLE,
    "v1/daemon/stats": UNREACHABLE,
  });
  await openConsole(page, "pagespeed_global_admin", "#/savings");
  await expect(page.getByTestId("savings-module-total")).toContainText("12.3 MB");
  await expect(page.getByTestId("savings-optimizer-unavailable")).toContainText("Not answering");
});

test("says so when no optimizer is configured", async ({ page }) => {
  await mockAdmin(page, "pagespeed_global_admin", {
    stats_json: STATS_GLOBAL,
    "v1/daemon/health": NOT_CONFIGURED,
    "v1/daemon/stats": NOT_CONFIGURED,
  });
  await openConsole(page, "pagespeed_global_admin", "#/savings");
  await expect(page.getByTestId("savings-optimizer-unavailable")).toContainText("Not configured");
  await expect(page.getByTestId("savings-module-total")).toContainText("12.3 MB");
});

test("flags an optimizer below the version floor and still shows its numbers", async ({ page }) => {
  await mockAdmin(page, "pagespeed_global_admin", {
    stats_json: STATS_GLOBAL,
    "v1/daemon/health": HEALTH_BELOW_FLOOR,
    "v1/daemon/stats": DAEMON_STATS,
  });
  await openConsole(page, "pagespeed_global_admin", "#/savings");
  await expect(page.getByTestId("savings-below-floor")).toBeVisible();
  await expect(page.getByTestId("savings-optimizer-total")).toContainText("673 KB");
});

test("empty statistics read as 'no traffic yet', not zeros", async ({ page }) => {
  await mockAdmin(page, "pagespeed_global_admin", {
    stats_json: STATS_EMPTY,
    "v1/daemon/health": HEALTH_OK,
    "v1/daemon/stats": DAEMON_STATS_EMPTY,
  });
  await openConsole(page, "pagespeed_global_admin", "#/savings");
  await expect(page.getByTestId("savings-empty")).toBeVisible();
  await expect(page.getByTestId("savings-optimizer-none")).toBeVisible();
  await expect(page.getByTestId("savings-module-table")).toBeHidden();
});

test("a net regression shows as a signed negative saving, and as larger", async ({ page }) => {
  const errors: Error[] = [];
  page.on("pageerror", (e) => errors.push(e));
  await mockAdmin(page, "pagespeed_global_admin", {
    stats_json: STATS_GLOBAL,
    "v1/daemon/health": HEALTH_OK,
    "v1/daemon/stats": DAEMON_STATS_REGRESSION,
  });
  await openConsole(page, "pagespeed_global_admin", "#/savings");
  await expect(page.getByTestId("savings-optimizer-regression")).toBeVisible();
  // The fixture serves 12,000 bytes for 10,000: the total counts the growth as -2,000 B
  // (shown with a true minus sign), and says the responses went out larger.
  await expect(page.getByTestId("savings-optimizer-total")).toContainText("20% larger");
  await expect(page.getByTestId("savings-optimizer-total")).toContainText("−1.95 KB of 9.77 KB");
  expect(errors).toEqual([]);
});

test("malformed serve_savings never reaches the UI as NaN", async ({ page }) => {
  const errors: Error[] = [];
  page.on("pageerror", (e) => errors.push(e));
  await mockAdmin(page, "pagespeed_global_admin", {
    stats_json: STATS_GLOBAL,
    "v1/daemon/health": HEALTH_OK,
    "v1/daemon/stats": DAEMON_STATS_MALFORMED,
  });
  await openConsole(page, "pagespeed_global_admin", "#/savings");
  await expect(page.getByTestId("savings-optimizer-none")).toBeVisible();
  await expect(page.getByTestId("savings-module-card")).not.toContainText("NaN");
  await expect(page.getByTestId("savings-optimizer-card")).not.toContainText("NaN");
  expect(errors).toEqual([]);
});

test("the chart fills in as samples arrive and announces its series", async ({ page }) => {
  const mock = await mockAdmin(page, "pagespeed_global_admin", {
    stats_json: (n: number) => statsWithSavings(1000 + n * 100),
    "v1/daemon/health": HEALTH_OK,
    "v1/daemon/stats": DAEMON_STATS,
  });
  await openConsole(page, "pagespeed_global_admin", "#/savings");
  await expect(page.getByTestId("savings-chart-warming")).toBeVisible();
  // One sample per refresh: wait for the second before a line exists.
  await expect
    .poll(() => mock.calls("stats_json"), { timeout: 15000 })
    .toBeGreaterThanOrEqual(2);
  const chart = page.getByRole("img", { name: /Savings rate \(bytes per second\)/ });
  await expect(chart).toBeVisible();
  // The latest value is a byte rate: a finite number with its byte unit — the
  // exact figure depends on poll spacing, so the shape is asserted, not the value.
  await expect(chart).toHaveAccessibleName(/Rewrite-time savings latest [0-9.]+ (B|KB|MB|GB|TB)\/s/);
});

for (const [name, viewport] of [
  ["desktop", { width: 1280, height: 900 }],
  ["phone", { width: 390, height: 844 }],
] as const) {
  test(`${name}: the chart's value axis shows its byte-rate numbers in full`, async ({ page }) => {
    await page.setViewportSize(viewport);
    // About 10 KB saved per second: labels like "9.77 KB/s", wider than the
    // chart library's default axis width.
    const mock = await mockAdmin(page, "pagespeed_global_admin", {
      stats_json: (n: number) => statsWithSavings(1000 + n * 50_000),
      "v1/daemon/health": HEALTH_OK,
      "v1/daemon/stats": DAEMON_STATS,
    });
    await openConsole(page, "pagespeed_global_admin", "#/savings");
    await expect.poll(() => mock.calls("stats_json"), { timeout: 15_000 }).toBeGreaterThanOrEqual(2);
    const fit = await valueAxisFit(page.getByTestId("savings-chart-card"));
    // The unit is printed once, above the axis; the labels are numbers.
    expect(fit.labels.every((s) => /^\d+(\.\d+)?$/.test(s))).toBe(true);
    await expect(page.getByTestId("savings-chart-card").getByTestId("chart-unit")).toHaveText("KB/s");
    expect(fit.plotLeft).toBeGreaterThanOrEqual(Math.ceil(fit.widest));
    expect(fit.plotLeft).toBeGreaterThanOrEqual(fit.widest + LABEL_INSET);
  });
}

test("navigating away and back keeps one clean live series", async ({ page }) => {
  const errors: Error[] = [];
  page.on("pageerror", (e) => errors.push(e));
  const mock = await mockAdmin(page, "pagespeed_global_admin", HEALTHY);
  await openConsole(page, "pagespeed_global_admin", "#/savings");
  await expect.poll(() => mock.calls("stats_json")).toBeGreaterThanOrEqual(1);
  await page.goto("http://console.test/pagespeed_global_admin/#/statistics");
  await page.goto("http://console.test/pagespeed_global_admin/#/savings");
  await expect(page.getByTestId("savings-module-total")).toContainText("12.3 MB");
  expect(errors).toEqual([]);
});

test("g then v opens the savings page", async ({ page }) => {
  await mockAdmin(page, "pagespeed_global_admin", HEALTHY);
  await openConsole(page, "pagespeed_global_admin", "#/statistics");
  await page.keyboard.press("g");
  await page.keyboard.press("v");
  await expect(page).toHaveURL(/#\/savings$/);
  await expect(page.getByRole("heading", { level: 1, name: "Savings" })).toBeVisible();
});

// The whole-server console with the two golden captures wired in: the
// optimizer's real stats page and the module's real statistics JSON.
function goldenReplies() {
  return {
    ...F.allReplies(),
    config: F.CONFIG_GLOBAL,
    stats_json: F.STATS_JSON_GLOBAL,
    "v1/daemon/stats": F.OPT_STATS_PAGE,
  };
}

test("explains an already-optimal type with the split and the verdict", async ({ page }) => {
  await mockAdmin(page, "pagespeed_global_admin", goldenReplies());
  await openConsole(page, "pagespeed_global_admin", "#/savings");
  await openCounted(page);
  const css = page.getByTestId("savings-split-css");
  await expect(css).toContainText("Already optimal");
  await expect(css).toContainText("1 resource"); // the golden's one judged CSS resource
  await expect(css).toContainText("108 KB"); // its original size: 110554 bytes, three significant digits
  // Only one share counted anything: no bar, and the shares that counted nothing are not listed.
  await expect(css.locator(".split-bar")).toHaveCount(0);
  await expect(css.locator(".split-figures dt")).toHaveText(["Already optimal"]);
  await expect(css).not.toContainText("Served compressed");
  await expect(page.getByTestId("savings-encodings-note")).toContainText("not served by this server");
  // No compressed copy was served, so the bytes are the optimized copies' own.
  await expect(page.getByTestId("savings-split-image")).toContainText("optimized bytes");
});

test("keys every split figure to its bar colour with a swatch", async ({ page }) => {
  await mockAdmin(page, "pagespeed_global_admin", twoShareCssReplies());
  await openConsole(page, "pagespeed_global_admin", "#/savings");
  await openCounted(page);
  const split = page.getByTestId("savings-split-css");
  // Each share's part class (theme.css): the bar segment and its swatch take the same one.
  const keys = ["part-neutral", "part-1", "part-compression"];
  const labels = ["Already optimal", "Optimized", "Served compressed"];
  const terms = split.locator(".split-figures dt");
  await expect(terms).toHaveCount(3);
  for (const [i, key] of keys.entries()) {
    await expect(terms.nth(i)).toHaveText(labels[i]);
    const swatch = terms.nth(i).locator(`.split-swatch.${key}`);
    await expect(swatch).toHaveCount(1);
    await expect(swatch).toHaveAttribute("aria-hidden", "true");
    // The swatch paints the same fill as its bar segment.
    const fill = await swatch.evaluate((el) => getComputedStyle(el).backgroundColor);
    // The fixture's CSS has no already-optimal bytes: that share draws no segment.
    const seg = split.locator(`.split-bar .${key}`);
    await expect(seg).toHaveCount(key === "part-neutral" ? 0 : 1);
    if (key !== "part-neutral") expect(await seg.evaluate((el) => getComputedStyle(el).backgroundColor)).toBe(fill);
  }
});

test("shows the served share where requests were answered from, with the excluded rest", async ({ page }) => {
  await mockAdmin(page, "pagespeed_global_admin", goldenReplies());
  await openConsole(page, "pagespeed_global_admin", "#/savings");
  const files = page.getByTestId("files-answered");
  await expect(files.getByRole("heading", { level: 2 })).toHaveText("Where CSS, JavaScript and image requests were answered from");
  const rate = files.getByTestId("savings-hit-rate");
  await expect(rate).toHaveText(/^Served optimized: \S+% of CSS, JavaScript and image requests$/);
  await expect(files).not.toContainText(/hit rate|in-place|cacheable resource/);
  // The counter caveat stays, one hover away.
  await expect(rate).toHaveAttribute("title", /Conditional and HEAD requests count as served\.$/);
  // Three rows, by the store or the origin that sent them, summing to the share's base.
  await expect(files.getByRole("rowheader")).toHaveText([
    "The optimizer's cache, optimized copy",
    "The optimizer's cache, stored original",
    "The origin",
    "Total",
  ]);
  const count = async (id: string) => Number((await files.getByTestId(id).locator("td").first().innerText()).replace(/,/g, ""));
  const rows = (await count("files-answered-optimized")) + (await count("files-answered-original")) + (await count("files-answered-origin"));
  expect(rows).toBe(Number((await files.getByTestId("files-answered-total").innerText()).replace(/,/g, "")));
  // This golden predates the per-type stored-original counters: the note says the cache's rows are totals.
  await expect(files.getByTestId("files-answered-note")).toHaveText(
    "Counts requests by a file's original URL. Rewritten .pagespeed. URLs are answered from the rewrite cache and are not counted here. " +
      "Requests whose type was never learned are not counted. " +
      "This module version does not count the optimizer's cache answers by type, so its two rows include files of other types.",
  );
  // The bar has a text alternative; the table is its twin.
  await expect(files.getByRole("img")).toHaveAccessibleName(/^The optimizer's cache, optimized copy: [\d,]+, /);
  await expect(page.getByTestId("savings-not-optimizable")).toContainText("requests not optimizable or not recorded");
  // Neither card of the optimizer nor the rewrite-time figures own the rate.
  await expect(page.getByTestId("savings-optimizer-card").getByTestId("savings-hit-rate")).toHaveCount(0);
  await expect(page.getByTestId("savings-module-card")).not.toContainText(/hit rate/i);
});

test("an older module keeps the old rate, labelled for what it divides by", async ({ page }) => {
  const oldModuleStats = JSON.parse(F.STATS_JSON_GLOBAL_BYTES);
  delete oldModuleStats.variables.ipro_daemon_fallthrough_css;
  delete oldModuleStats.variables.ipro_daemon_fallthrough_js;
  delete oldModuleStats.variables.ipro_daemon_fallthrough_image;
  delete oldModuleStats.variables.process_start_ms;
  await mockAdmin(page, "pagespeed_global_admin", {
    ...goldenReplies(),
    stats_json: F.ok(oldModuleStats),
  });
  await openConsole(page, "pagespeed_global_admin", "#/savings");
  await expect(page.getByTestId("files-answered")).toContainText("requests of every type");
  await expect(page.getByTestId("savings-hit-rate")).toHaveAttribute("title", /pages included/);
  await expect(page.getByTestId("files-answered-note")).toContainText("does not count CSS, JavaScript and images separately");
  await expect(page.getByTestId("savings-not-optimizable")).toHaveCount(0);
});

test("an older optimizer shows stored encodings as no data", async ({ page }) => {
  const oldOptimizerStats = {
    thread_pool: { size: 4 },
    serve_savings: { css: { original_bytes: 1000, optimized_bytes: 900, hits: 5 } },
  };
  await mockAdmin(page, "pagespeed_global_admin", {
    ...goldenReplies(),
    "v1/daemon/stats": F.ok(oldOptimizerStats),
  });
  await openConsole(page, "pagespeed_global_admin", "#/savings");
  await expect(page.getByTestId("savings-encodings-note")).toContainText("no data");
});

// The golden optimizer capture, with CSS served only as stored compressed
// copies: 4 requests, 64.2 KB sent of a 432 KB original.
function compressedCssReplies() {
  const golden = JSON.parse(F.OPT_STATS_PAGE_BYTES) as Record<string, Record<string, unknown>>;
  return {
    ...goldenReplies(),
    "v1/daemon/stats": F.ok({
      ...golden,
      serve_savings: {
        ...golden.serve_savings,
        css: {
          by_encoding: { br: { bytes: 50_741, hits: 3 }, gzip: { bytes: 15_000, hits: 1 }, identity: { bytes: 0, hits: 0 } },
          hits: 4,
          optimized_bytes: 65_741,
          original_bytes: 442_368,
        },
      },
    }),
  };
}

test("a type's saving is stated once, under its name, and matches the table", async ({ page }) => {
  await mockAdmin(page, "pagespeed_global_admin", compressedCssReplies());
  await openConsole(page, "pagespeed_global_admin", "#/savings");
  await openCounted(page);
  const css = page.getByTestId("savings-split-css");
  const summary = css.getByTestId("savings-split-summary");
  await expect(summary).toHaveCount(1);
  await expect(summary).toHaveText(
    "Saved 368 KB of 432 KB (85%), measured in transfer bytes, because compressed copies were served",
  );
  // Directly under the type's name (one share: no bar), above the rows.
  expect(await summary.evaluate((el) => el.previousElementSibling?.tagName === "H4" && el.nextElementSibling?.tagName === "DL")).toBe(true);
  // The same figures as the CSS row of the optimizer's card (its bar cell is not read out).
  const cells = page.getByTestId("savings-optimizer-table").getByRole("row", { name: /^CSS/ }).getByRole("cell");
  const [original, , saved, smaller] = await Promise.all([0, 1, 2, 3].map((i) => cells.nth(i).innerText()));
  await expect(summary).toContainText(`Saved ${saved} of ${original} (${smaller})`);
  // The rows: no "Optimized" row with 0 requests; bytes sent on "Served compressed".
  await expect(css.locator(".split-figures dt", { hasText: /^Optimized$/ })).toHaveCount(0);
  await expect(css.locator(".split-figures dd").last()).toHaveText("4 requests · 64.2 KB sent");
  // No nested parentheses anywhere in the block.
  expect(await css.innerText()).not.toMatch(/\([^)]*\(/);
});

test("a row with one request says request, not requests", async ({ page }) => {
  const golden = JSON.parse(F.OPT_STATS_PAGE_BYTES) as Record<string, Record<string, unknown>>;
  await mockAdmin(page, "pagespeed_global_admin", {
    ...goldenReplies(),
    "v1/daemon/stats": F.ok({
      ...golden,
      serve_savings: {
        ...golden.serve_savings,
        css: {
          by_encoding: { br: { bytes: 50_741, hits: 1 }, identity: { bytes: 0, hits: 0 } },
          hits: 1,
          optimized_bytes: 50_741,
          original_bytes: 442_368,
        },
      },
    }),
  });
  await openConsole(page, "pagespeed_global_admin", "#/savings");
  await openCounted(page);
  const rows = page.getByTestId("savings-split-css").locator(".split-figures dd");
  await expect(rows.last()).toHaveText("1 request · 49.6 KB sent");
});

test("the already-optimal row separates its figures like the other rows", async ({ page }) => {
  await mockAdmin(page, "pagespeed_global_admin", goldenReplies());
  await openConsole(page, "pagespeed_global_admin", "#/savings");
  // The golden capture: 3 CSS requests, one judged resource of 110554 bytes.
  await expect(page.getByTestId("savings-split-css").locator(".split-figures dd").nth(0)).toHaveText(
    "3 requests · 1 resource, 108 KB original",
  );
});

test("a type served uncompressed states its saving in optimized bytes", async ({ page }) => {
  await mockAdmin(page, "pagespeed_global_admin", goldenReplies());
  await openConsole(page, "pagespeed_global_admin", "#/savings");
  const image = page.getByTestId("savings-split-image");
  await expect(image.getByTestId("savings-split-summary")).toHaveText(
    "Saved 391 KB of 488 KB (80%), measured in optimized bytes",
  );
  await expect(image.locator(".split-figures dd").nth(1)).toHaveText("2 requests");
});

// The golden optimizer capture, with CSS served both as optimized copies
// and as stored compressed ones: a bar of two shares.
function twoShareCssReplies() {
  const golden = JSON.parse(F.OPT_STATS_PAGE_BYTES) as Record<string, Record<string, unknown>>;
  return {
    ...goldenReplies(),
    "v1/daemon/stats": F.ok({
      ...golden,
      serve_savings: {
        ...golden.serve_savings,
        css: {
          by_encoding: { br: { bytes: 50_741, hits: 3 }, gzip: { bytes: 0, hits: 0 }, identity: { bytes: 180_000, hits: 5 } },
          hits: 8,
          optimized_bytes: 230_741,
          original_bytes: 884_736,
        },
      },
    }),
  };
}

test("a bar draws each share as a fill of its own, a gap apart", async ({ page }) => {
  await mockAdmin(page, "pagespeed_global_admin", twoShareCssReplies());
  await openConsole(page, "pagespeed_global_admin", "#/savings");
  await openCounted(page);
  const shares = page.getByTestId("savings-split-css").locator(".split-bar > .bar-fill");
  await expect(shares).toHaveCount(2);
  await expect(shares.nth(0)).toHaveClass(/\bpart-1\b/);
  await expect(shares.nth(1)).toHaveClass(/\bpart-compression\b/);
  const [served, encoded] = await shares.evaluateAll((els) =>
    els.map((el) => {
      const r = el.getBoundingClientRect();
      return { left: r.left, right: r.right, width: r.width, fill: getComputedStyle(el).backgroundColor };
    }),
  );
  // Sized by their counts (5 and 3 requests), and never touching.
  expect(served.width / encoded.width).toBeCloseTo(5 / 3, 1);
  expect(encoded.left - served.right).toBeGreaterThanOrEqual(2);
  expect(served.fill).not.toBe(encoded.fill);
  // No share is a slab in the text colour.
  const text = await page.getByTestId("savings-split-css").evaluate((el) => getComputedStyle(el).color);
  expect([served.fill, encoded.fill]).not.toContain(text);
});

test("the legend of a bar runs along one line: each share's name next to its count", async ({ page }) => {
  await page.setViewportSize({ width: 1920, height: 1080 });
  await mockAdmin(page, "pagespeed_global_admin", twoShareCssReplies());
  await openConsole(page, "pagespeed_global_admin", "#/savings");
  await openCounted(page);
  // With room to spare: also where the system's font is wider.
  await widenText(page);
  for (const key of ["css"]) {
    const shares = page.getByTestId(`savings-split-${key}`).locator(".split-figures > div");
    // evaluateAll reads what is there at once: wait for the optimizer's figures to be drawn first.
    await expect(shares).toHaveCount(3);
    const rows = await shares
      .evaluateAll((els) =>
        els.map((el) => {
          const name = (el.querySelector("dt") as HTMLElement).getBoundingClientRect();
          const count = (el.querySelector("dd") as HTMLElement).getBoundingClientRect();
          return {
            top: Math.round(el.getBoundingClientRect().top),
            nameRight: name.right,
            countLeft: count.left,
            sameLine: count.top < name.bottom,
            fits: el.scrollWidth <= el.clientWidth,
          };
        }),
      );
    expect(rows).toHaveLength(3);
    // One line for the three shares on a wide card...
    expect(new Set(rows.map((r) => r.top)).size, `${key}: legend lines`).toBe(1);
    // ...and each count follows its name, not on a line below it, nor past its share.
    for (const r of rows) {
      expect(r.sameLine).toBe(true);
      expect(r.countLeft).toBeGreaterThanOrEqual(r.nameRight);
      expect(r.fits, `${key}: a share's text stays inside it`).toBe(true);
    }
  }
});

test("on a laptop window the legend of a bar takes two lines at most", async ({ page }) => {
  await page.setViewportSize({ width: 1440, height: 900 });
  await mockAdmin(page, "pagespeed_global_admin", twoShareCssReplies());
  await openConsole(page, "pagespeed_global_admin", "#/savings");
  await openCounted(page);
  for (const key of ["css"]) {
    const shares = page.getByTestId(`savings-split-${key}`).locator(".split-figures > div");
    await expect(shares).toHaveCount(3);
    const tops = await shares
      .evaluateAll((els) => els.map((el) => Math.round(el.getBoundingClientRect().top)));
    expect(tops).toHaveLength(3);
    expect(new Set(tops).size, `${key}: legend lines`).toBeLessThanOrEqual(2);
  }
});

test("on a phone the legend wraps inside its card", async ({ page }) => {
  await page.setViewportSize({ width: 390, height: 844 });
  await mockAdmin(page, "pagespeed_global_admin", twoShareCssReplies());
  await openConsole(page, "pagespeed_global_admin", "#/savings");
  await openCounted(page);
  const card = await page.getByTestId("savings-counted").evaluate((el) => el.getBoundingClientRect().right);
  const cells = page.getByTestId("savings-split-css").locator(".split-figures dt, .split-figures dd");
  await expect(cells).toHaveCount(6);
  const rights = await cells
    .evaluateAll((els) => els.map((el) => el.getBoundingClientRect().right));
  expect(rights.length).toBe(6);
  for (const right of rights) expect(right).toBeLessThanOrEqual(card);
  expect(await page.evaluate(() => document.documentElement.scrollWidth <= document.documentElement.clientWidth)).toBe(true);
});

test("a type with no traffic says so instead of showing zeroes", async ({ page }) => {
  await mockAdmin(page, "pagespeed_global_admin", goldenReplies());
  await openConsole(page, "pagespeed_global_admin", "#/savings");
  const js = page.getByTestId("savings-split-js");
  await expect(js).toContainText("No JavaScript seen yet.");
});

test("the module table heads its percentage column", async ({ page }) => {
  await mockAdmin(page, "pagespeed_global_admin", HEALTHY);
  await openConsole(page, "pagespeed_global_admin", "#/savings");
  await openCounted(page);
  await expect(
    page.getByTestId("savings-module-table").getByRole("columnheader", { name: "Saved %" }),
  ).toBeVisible();
});

test("stamps each card with its own time base", async ({ page }) => {
  await mockAdmin(page, "pagespeed_global_admin", goldenReplies());
  await openConsole(page, "pagespeed_global_admin", "#/savings");
  await expect(page.getByTestId("since-module")).toContainText("Since the web server started");
  await expect(page.getByTestId("since-optimizer")).toContainText("Since the optimizer started");
  // The per-host table left the optimizer card and took its time base along.
  const hostStamp = page.getByTestId("savings-by-host-card").getByTestId("since-by-host");
  await expect(hostStamp).toHaveText(await page.getByTestId("since-optimizer").innerText());
  expect(await hostStamp.getAttribute("title")).toEqual(await page.getByTestId("since-optimizer").getAttribute("title"));
  // Each stamp carries its own base: the module's and the optimizer's
  // start times differ in the goldens, and so do their tooltips.
  const moduleIso = await page.getByTestId("since-module").getAttribute("title");
  const optimizerIso = await page.getByTestId("since-optimizer").getAttribute("title");
  expect(moduleIso).toBeTruthy();
  expect(optimizerIso).toBeTruthy();
  expect(moduleIso).not.toEqual(optimizerIso);
});

test("the hit rate carries the module's time base, not the optimizer's", async ({ page }) => {
  await mockAdmin(page, "pagespeed_global_admin", goldenReplies());
  await openConsole(page, "pagespeed_global_admin", "#/savings");
  await openCounted(page);
  const files = page.getByTestId("files-answered");
  await expect(files.getByTestId("savings-hit-rate")).toContainText("%");
  // The rate is computed from module counters, so its stamp and its window are the module's.
  const stamp = files.getByTestId("since-hit-rate");
  await expect(stamp).toContainText("Since the web server started");
  await expect(stamp).toHaveText(await page.getByTestId("since-module").innerText());
  expect(await stamp.getAttribute("title")).toEqual(await page.getByTestId("since-module").getAttribute("title"));
  await expect(files).toHaveAttribute("data-source", "module");
  await expect(files).toHaveAttribute("data-window", /^since the web server started/);
});

test("an older module and optimizer read 'since restart'", async ({ page }) => {
  await mockAdmin(page, "pagespeed_global_admin", HEALTHY);
  await openConsole(page, "pagespeed_global_admin", "#/savings");
  await expect(page.getByTestId("since-module")).toHaveText(/^\s*Since the web server last started\s*$/);
  await expect(page.getByTestId("since-optimizer")).toHaveText(/^\s*Since the optimizer last started\s*$/);
  await expect(page.getByTestId("warming-pill")).toHaveCount(0);
});

test("a two-minute-old optimizer shows too early for figures, not a percentage", async ({ page }) => {
  // The module golden carries no rewrite-savings counters, so the module
  // total gets the realistic rewrite counters of the existing whole-server
  // fixture next to the golden's own (unchanged) values.
  const golden = JSON.parse(F.STATS_JSON_GLOBAL_BYTES);
  const withRewrites = {
    ...golden,
    variables: { ...(STATS_GLOBAL.body as { variables: Record<string, number> }).variables, ...golden.variables },
  };
  await mockAdmin(page, "pagespeed_global_admin", {
    ...goldenReplies(),
    stats_json: F.ok(withRewrites),
    "v1/daemon/stats": F.optStatsStarted(2 * 60_000),
  });
  await openConsole(page, "pagespeed_global_admin", "#/savings");
  await expect(page.getByTestId("warming-pill").first()).toContainText("too early for figures");
  // The missing share is said in words, next to the figure it belongs to.
  const total = page.getByTestId("savings-optimizer-total");
  await expect(total).toContainText("Too early for figures");
  await expect(total.locator(".detail")).toHaveText(/^−?[\d.,]+ [KMG]?B of [\d.,]+ [KMG]?B$/);
  await expect(total).not.toContainText("%");
  await expect(total).not.toContainText("—");
  // The module base is days old in the golden; its percentage stays.
  await expect(page.getByTestId("savings-module-total")).toContainText("%");
});

test("a web server restarted minutes ago: the module's shares are a sentence, not a dash", async ({ page }) => {
  // The realistic rewrite counters next to the golden's own values, with a
  // module start three minutes old; the optimizer has been up for a day.
  const golden = JSON.parse(F.STATS_JSON_GLOBAL_BYTES);
  const variables = { ...(STATS_GLOBAL.body as { variables: Record<string, number> }).variables, ...golden.variables };
  await mockAdmin(page, "pagespeed_global_admin", {
    ...goldenReplies(),
    stats_json: () => F.ok({ ...golden, variables: { ...variables, process_start_ms: Date.now() - 3 * 60_000 } }),
    "v1/daemon/stats": F.optStatsStarted(26 * 3_600_000),
  });
  await openConsole(page, "pagespeed_global_admin", "#/savings");
  await expect(page.getByTestId("since-module").getByTestId("warming-pill")).toContainText("too early for figures");
  // The total keeps its figure and its base; the share is said in words.
  const total = page.getByTestId("savings-module-total");
  await expect(total.locator(".detail")).toHaveText(/^of [\d.,]+ [KMG]?B; too early for figures$/);
  await expect(total).not.toContainText("%");
  await expect(total).not.toContainText("—");
  // The hit rate is counted by the module, so it waits too; the table keeps its counts.
  const rate = page.getByTestId("savings-hit-rate");
  await expect(rate).toHaveText("Served optimized: too early for figures");
  await expect(page.getByTestId("files-answered-total")).toHaveText(/^[\d,]+$/);
  // The optimizer's own base is a day old: its percentage stays.
  await expect(page.getByTestId("savings-optimizer-total")).toContainText("%");
});

test("the per-host console mutes the server-wide optimizer card and links on", async ({ page }) => {
  await mockAdmin(page, "pagespeed_admin", {
    ...goldenReplies(),
    config: F.CONFIG_VHOST,
  });
  await openConsole(page, "pagespeed_admin", "#/savings");
  const note = page.getByTestId("optimizer-scope-note");
  await expect(note).toContainText("The optimizer serves all hosts, so these are whole-server figures.");
  await expect(note.locator("a")).toHaveAttribute("href", /pagespeed_global_admin\/#\/savings$/);
  await expect(page.getByTestId("savings-optimizer-card")).toHaveClass(/card-muted/);
  await expect(page.getByTestId("savings-module-card").locator(".scope-chip")).toHaveCount(0);
  await expect(page.getByTestId("savings-optimizer-card").locator(".scope-chip")).toHaveText("whole server");
});

// The muting must show in both schemes: in dark, the card's background
// token equals the surface, so a background change alone is invisible.
for (const scheme of ["light", "dark"] as const) {
  test.describe(`the muted per-host optimizer card (${scheme})`, () => {
    test.use({ colorScheme: scheme });
    test("is visibly set apart from the host's own card", async ({ page }) => {
      await mockAdmin(page, "pagespeed_admin", { ...goldenReplies(), config: F.CONFIG_VHOST });
      await openConsole(page, "pagespeed_admin", "#/savings");
      const muted = page.getByTestId("savings-optimizer-card");
      const own = page.getByTestId("savings-chart-card");
      await expect(muted).toHaveClass(/card-muted/);
      await expect(muted).toHaveCSS("border-top-style", "dashed");
      await expect(own).toHaveCSS("border-top-style", "solid");
      if (scheme === "dark") {
        const opacity = Number(await muted.evaluate((el) => getComputedStyle(el).opacity));
        expect(opacity).toBeLessThan(1);
      }
    });
  });
}

test("the chart draws the logged history on the first visit", async ({ page }) => {
  await mockAdmin(page, "pagespeed_global_admin", {
    stats_json: (n: number) => statsWithSavings(1000 + n * 100),
    "v1/daemon/health": HEALTH_OK,
    "v1/daemon/stats": DAEMON_STATS,
    graphs: F.graphsDeliveredHistory(),
  });
  await openConsole(page, "pagespeed_global_admin", "#/savings");
  // Nine hours of log history: a line before a second live sample.
  await expect(page.getByTestId("savings-chart-window")).toContainText(/^\s*Savings rate, last 9 h/);
  await expect(page.getByRole("img", { name: /Savings rate \(bytes per second\)/ })).toBeVisible();
});

test("the chart names its real window and shows latest values in the card", async ({ page }) => {
  await mockAdmin(page, "pagespeed_global_admin", goldenReplies());
  await openConsole(page, "pagespeed_global_admin", "#/savings");
  const heading = page.getByTestId("savings-chart-window");
  // The chart first renders from the SECOND sample (chartView stays null
  // under two) and the poll interval is 5 s, while Playwright's default
  // expect timeout is also 5 s -- so these assertions get 15 s, keeping
  // the second poll inside the window instead of racing it.
  await expect(heading).toContainText(/Savings rate, last \d+ (s|min)/, { timeout: 15_000 });
  await expect(page.getByTestId("savings-chart-legend")).toContainText("Rewrite-time savings", { timeout: 15_000 });
  await expect(page.getByTestId("savings-chart-legend")).not.toContainText("--", { timeout: 15_000 });
  // The latest rate reads as bytes per second through the shared byte formatter, never a bare "N/s".
  await expect(page.getByTestId("savings-chart-legend").locator(".legend-value").first()).toHaveText(
    /^\d+(\.\d+)? (B|KB|MB|GB|TB)\/s$/,
    { timeout: 15_000 },
  );
});

test("the chart carries a text alternative and keeps its legend inside the card", async ({ page }) => {
  await mockAdmin(page, "pagespeed_global_admin", goldenReplies());
  await openConsole(page, "pagespeed_global_admin", "#/savings");
  await expect(page.getByRole("heading", { level: 1, name: "Savings" })).toBeVisible();
  const card = page.getByTestId("savings-chart-card");
  const summary = card.locator(".chart-summary-text");
  await expect(summary).toHaveCount(1, { timeout: 15_000 });
  await expect(summary).toContainText(/latest/);
  await expect(card).toHaveCSS("overflow", "hidden");
});

test.describe("serve savings per host", () => {
  test("the golden capture survives the mock unchanged", () => {
    expect(JSON.stringify(JSON.parse(F.OPT_STATS_PAGE_BYTES))).toBe(F.OPT_STATS_PAGE_BYTES);
  });

  test("the whole-server console lists the optimizer's savings per host, most served first", async ({ page }) => {
    await mockAdmin(page, "pagespeed_global_admin", { ...F.allReplies(), config: F.CONFIG_GLOBAL, "v1/daemon/stats": F.OPT_STATS_PAGE });
    await openConsole(page, "pagespeed_global_admin", "#/savings");
    const table = page.getByTestId("savings-by-host");
    await expect(table.locator("tbody tr")).toHaveCount(2);
    await expect(table.locator("tbody tr").first()).toContainText("www.example.com");
    await expect(table.locator("tbody tr").nth(1)).toContainText("static.example.com");
    await expect(table.locator("tbody tr").nth(1)).toContainText("80%");
    await expect(page.getByTestId("savings-by-host-other")).toHaveCount(0);
  });

  test("the per-host table is a card of its own in the By host section, after the chart", async ({ page }) => {
    await page.setViewportSize({ width: 1440, height: 900 });
    await mockAdmin(page, "pagespeed_global_admin", { ...F.allReplies(), config: F.CONFIG_GLOBAL, "v1/daemon/stats": F.OPT_STATS_PAGE });
    await openConsole(page, "pagespeed_global_admin", "#/savings");
    const section = page.getByTestId("savings-by-host-section");
    await expect(section.getByRole("heading", { level: 2 })).toHaveText("By host");
    const card = section.getByTestId("savings-by-host-card");
    await expect(card.getByRole("heading", { level: 3 })).toHaveText("Counted by the optimizer, by host");
    await expect(card.getByTestId("savings-by-host")).toBeVisible();
    await expect(card).toContainText("Measured in transfer bytes");
    await expect(card).toHaveAttribute("data-source", "optimizer");
    await expect(page.getByTestId("savings-optimizer-card").getByTestId("savings-by-host")).toHaveCount(0);
    const rect = (id: string) => page.getByTestId(id).evaluate((el) => el.getBoundingClientRect().toJSON() as DOMRect);
    const [chart, hosts, optimizer] = await Promise.all(["savings-chart-card", "savings-by-host-card", "savings-optimizer-card"].map(rect));
    expect(hosts.top).toBeGreaterThan(chart.bottom);
    expect(Math.abs(hosts.width - optimizer.width)).toBeLessThanOrEqual(1);
  });

  test("phone: the per-host card follows the chart at the optimizer card's width", async ({ page }) => {
    await page.setViewportSize({ width: 390, height: 844 });
    await mockAdmin(page, "pagespeed_global_admin", { ...F.allReplies(), config: F.CONFIG_GLOBAL, "v1/daemon/stats": F.OPT_STATS_PAGE });
    await openConsole(page, "pagespeed_global_admin", "#/savings");
    const rect = (id: string) => page.getByTestId(id).evaluate((el) => el.getBoundingClientRect().toJSON() as DOMRect);
    const [optimizer, chart, hosts] = await Promise.all(["savings-optimizer-card", "savings-chart-card", "savings-by-host-card"].map(rect));
    expect(chart.top).toBeGreaterThan(optimizer.bottom);
    expect(hosts.top).toBeGreaterThan(chart.bottom);
    for (const card of [chart, hosts]) expect(Math.abs(card.width - optimizer.width)).toBeLessThanOrEqual(1);
  });

  test("no per-host card when the optimizer does not answer", async ({ page }) => {
    await mockAdmin(page, "pagespeed_global_admin", { ...F.allReplies(), config: F.CONFIG_GLOBAL, "v1/daemon/health": UNREACHABLE, "v1/daemon/stats": UNREACHABLE });
    await openConsole(page, "pagespeed_global_admin", "#/savings");
    await expect(page.getByTestId("savings-optimizer-unavailable")).toBeVisible();
    await expect(page.getByTestId("savings-by-host-card")).toHaveCount(0);
  });

  test("with a lens, that host's figures lead the page, above the whole-server figures", async ({ page }) => {
    await mockAdmin(page, "pagespeed_global_admin", { ...F.allReplies(), config: F.CONFIG_GLOBAL, "v1/daemon/stats": F.OPT_STATS_PAGE });
    await openConsole(page, "pagespeed_global_admin", "#/savings?lens=static.example.com");
    const figures = page.getByTestId("savings-lens-host");
    await expect(figures).toContainText("static.example.com");
    await expect(figures).toContainText("80%");
    await expect(figures).toContainText("2 responses");
    await expect(page.getByTestId("savings-by-host")).toHaveCount(0);
    // First on the page, then the rest under a head that says it is not filtered.
    const first = await page.locator("main .page > section, main .page > h2").first().getAttribute("data-testid");
    expect(first).toBe("savings-by-host-section");
    await expect(page.getByTestId("savings-whole-server")).toHaveText("Whole-server figures (not filtered)");
    await expect(page.getByTestId("lens-note")).toHaveCount(0);
    await expect(page.getByTestId("host-lens-text")).toHaveCount(0);
    // The scope line names the filter, and which figures it leaves alone.
    await expect(page.getByTestId("savings-scope")).toHaveText(
      "Filtered to static.example.com. Cards marked whole server are not filtered.",
    );
    await page.getByTestId("host-lens").getByRole("combobox", { name: "Host" }).selectOption("");
    await expect(page.getByTestId("savings-scope")).toHaveText("Whole server (all hosts)");
  });

  test("a lens host the optimizer has not served says so", async ({ page }) => {
    await mockAdmin(page, "pagespeed_global_admin", { ...F.allReplies(), config: F.CONFIG_GLOBAL, "v1/daemon/stats": F.OPT_STATS_PAGE });
    await openConsole(page, "pagespeed_global_admin", "#/savings?lens=nothing.example");
    await expect(page.getByTestId("savings-host-none")).toContainText("No responses counted for nothing.example");
  });

  test("an optimizer that predates per-host savings: the lens says so, nothing breaks", async ({ page }) => {
    const errors: string[] = [];
    page.on("pageerror", (e) => errors.push(e.message));
    await mockAdmin(page, "pagespeed_global_admin", { ...F.allReplies(), config: F.CONFIG_GLOBAL, "v1/daemon/stats": F.OPT_STATS_PAGE_PRE_HOSTS });
    await openConsole(page, "pagespeed_global_admin", "#/savings?lens=www.example.com");
    await expect(page.getByTestId("savings-host-unsupported")).toContainText("does not report savings per host");
    await expect(page.getByTestId("savings-optimizer-total")).toBeVisible();
    await page.getByTestId("host-lens").getByRole("combobox", { name: "Host" }).selectOption("");
    await expect(page.getByTestId("savings-host-unsupported")).toHaveCount(0);
    await expect(page.getByTestId("savings-optimizer-total")).toBeVisible();
    await expect(page.getByTestId("savings-by-host")).toHaveCount(0);
    expect(errors).toEqual([]);
  });

  test("a per-vhost console shows its own host's optimizer savings", async ({ page }) => {
    await mockAdmin(page, "pagespeed_admin", { ...F.allReplies(), config: F.CONFIG_VHOST_STATIC, "v1/daemon/stats": F.OPT_STATS_PAGE });
    await openConsole(page, "pagespeed_admin", "#/savings");
    const own = page.getByTestId("savings-this-host");
    await expect(own).toContainText("static.example.com");
    await expect(own).toContainText("80%");
    await expect(page.getByTestId("savings-optimizer-card")).not.toHaveClass(/card-muted/);
    await expect(page.getByTestId("host-lens")).toHaveCount(0);
  });

  test("a per-vhost console whose host the optimizer has no row for keeps the server-wide note", async ({ page }) => {
    await mockAdmin(page, "pagespeed_admin", { ...F.allReplies(), "v1/daemon/stats": F.OPT_STATS_PAGE_PRE_HOSTS });
    await openConsole(page, "pagespeed_admin", "#/savings");
    await expect(page.getByTestId("savings-optimizer-card")).toHaveClass(/card-muted/);
    await expect(page.getByTestId("optimizer-scope-note")).toBeVisible();
    await expect(page.getByTestId("savings-this-host")).toHaveCount(0);
  });

  test("an optimizer host row with markup in its name is never shown", async ({ page }) => {
    const dialogs: string[] = [];
    page.on("dialog", (d) => {
      dialogs.push(d.message());
      void d.dismiss();
    });
    await mockAdmin(page, "pagespeed_global_admin", { ...F.allReplies(), config: F.CONFIG_GLOBAL, "v1/daemon/stats": F.OPT_STATS_HOSTS_HOSTILE });
    await openConsole(page, "pagespeed_global_admin", "#/savings");
    const table = page.getByTestId("savings-by-host");
    await expect(table.locator("tbody tr")).toHaveCount(2);
    // The repeated host is one row with both rows' serves; the rows whose
    // names are not host names count under "Other hosts", so the table
    // still adds up.
    await expect(table.locator("tbody tr").first()).toContainText("www.example.com");
    await expect(table.locator("tbody tr").first().locator("td").first()).toHaveText("7");
    await expect(page.getByTestId("savings-by-host-other")).toContainText("Other hosts");
    await expect(page.getByTestId("savings-by-host-other").locator("td").first()).toHaveText("14");
    await expect(page.locator("main img")).toHaveCount(0);
    await expect(table).not.toContainText("NaN");
    await expect(table).not.toContainText("img");
    expect(dialogs).toEqual([]);
  });

  test("the hosts the optimizer served feed the lens", async ({ page }) => {
    await mockAdmin(page, "pagespeed_global_admin", { ...F.allReplies(), config: F.CONFIG_GLOBAL, "v1/daemon/stats": F.OPT_STATS_PAGE });
    await openConsole(page, "pagespeed_global_admin", "#/savings");
    await expect(page.getByTestId("savings-by-host")).toBeVisible();
    await expect(page.getByTestId("host-lens").locator("option")).toHaveText(["All hosts", "static.example.com", "www.example.com"]);
  });

  test("phone: the per-host table does not scroll the page sideways", async ({ page }) => {
    await page.setViewportSize({ width: 390, height: 844 });
    await mockAdmin(page, "pagespeed_global_admin", { ...F.allReplies(), config: F.CONFIG_GLOBAL, "v1/daemon/stats": F.OPT_STATS_PAGE });
    await openConsole(page, "pagespeed_global_admin", "#/savings");
    await expect(page.getByTestId("savings-by-host")).toBeVisible();
    expect(
      await page.evaluate(() => document.scrollingElement!.scrollWidth <= document.scrollingElement!.clientWidth + 1),
    ).toBe(true);
  });
});

// ── A per-host console and the module's site marker ─────────────────
// The console is opened as www.example.test (F.CONFIG_VHOST); the site's
// primary name, which the module marks, is example.test.

test("a per-vhost console shows the row the module marks, under that row's own name", async ({ page }) => {
  await mockAdmin(page, "pagespeed_admin", { ...F.allReplies(), config: F.CONFIG_VHOST, "v1/daemon/stats": F.OPT_STATS_SITE_ROW });
  await openConsole(page, "pagespeed_admin", "#/savings");
  const own = page.getByTestId("savings-this-host");
  await expect(own).toContainText("Saved for example.test");
  await expect(own).toContainText("75%");
  await expect(own).toContainText("4 responses");
  await expect(page.getByTestId("savings-optimizer-card")).not.toHaveClass(/card-muted/);
  await expect(page.getByTestId("savings-host-none")).toHaveCount(0);
});

test("a marked block without that row stays muted and names the site", async ({ page }) => {
  await mockAdmin(page, "pagespeed_admin", { ...F.allReplies(), config: F.CONFIG_VHOST, "v1/daemon/stats": F.OPT_STATS_SITE_NO_ROW });
  await openConsole(page, "pagespeed_admin", "#/savings");
  await expect(page.getByTestId("savings-optimizer-card")).toHaveClass(/card-muted/);
  await expect(page.getByTestId("savings-host-none")).toContainText("No responses counted for example.test");
});

test("a block marked with no site stays muted and names none", async ({ page }) => {
  await mockAdmin(page, "pagespeed_admin", { ...F.allReplies(), config: F.CONFIG_VHOST, "v1/daemon/stats": F.OPT_STATS_SITE_NONE });
  await openConsole(page, "pagespeed_admin", "#/savings");
  await expect(page.getByTestId("savings-optimizer-card")).toHaveClass(/card-muted/);
  await expect(page.getByTestId("optimizer-scope-note")).toBeVisible();
  await expect(page.getByTestId("savings-this-host")).toHaveCount(0);
  await expect(page.getByTestId("savings-optimizer-card")).not.toContainText("www.example.test");
});

test("an unusable marker never falls back to matching the console's name", async ({ page }) => {
  const dialogs: string[] = [];
  page.on("dialog", (d) => {
    dialogs.push(d.message());
    void d.dismiss();
  });
  await mockAdmin(page, "pagespeed_admin", { ...F.allReplies(), config: F.CONFIG_VHOST, "v1/daemon/stats": F.OPT_STATS_SITE_UNUSABLE });
  await openConsole(page, "pagespeed_admin", "#/savings");
  await expect(page.getByTestId("savings-optimizer-card")).toHaveClass(/card-muted/);
  await expect(page.getByTestId("savings-this-host")).toHaveCount(0);
  await expect(page.locator("main img")).toHaveCount(0);
  expect(dialogs).toEqual([]);
});

test("against a module that sends every site's rows, a per-vhost console matches by name only", async ({ page }) => {
  await mockAdmin(page, "pagespeed_admin", { ...F.allReplies(), config: F.CONFIG_VHOST, "v1/daemon/stats": F.OPT_STATS_PAGE });
  await openConsole(page, "pagespeed_admin", "#/savings");
  await expect(page.getByTestId("savings-optimizer-card")).toHaveClass(/card-muted/);
  await expect(page.getByTestId("savings-host-none")).toContainText("No responses counted for www.example.test");
  await expect(page.getByTestId("savings-optimizer-card")).not.toContainText("static.example.com");
});

test("lists why content was not optimized, with the fix and the setting's current value", async ({ page }) => {
  const golden = JSON.parse(F.STATS_JSON_GLOBAL_BYTES);
  const variables = {
    ...(STATS_GLOBAL.body as { variables: Record<string, number> }).variables,
    ...golden.variables,
    resource_url_domain_rejections: 96,
    image_rewrites_dropped_due_to_load: 12,
    image_rewrites_dropped_nosaving_noresize: 4,
  };
  await mockAdmin(page, "pagespeed_global_admin", {
    ...goldenReplies(),
    stats_json: () => F.ok({ ...golden, variables: { ...variables, process_start_ms: Date.now() - 26 * 3_600_000 } }),
    config: F.ok({
      config: "Version: 15: on\n\nFilters\nah\tAdd Head\n\nOptions\n  ImageMaxRewritesAtOnce (imrao)  2\n",
      effective_config: "Version: 15: on\n\nFilters\nah\tAdd Head\n\nOptions\n  ImageMaxRewritesAtOnce (imrao)  4\n",
      scope: "global",
      host: "",
    }),
  });
  await openConsole(page, "pagespeed_global_admin", "#/savings");
  const reasons = page.getByTestId("savings-reasons").getByRole("listitem");
  await expect(reasons).toHaveCount(2);
  await expect(reasons.nth(0)).toContainText("Domain not authorized 96");
  await expect(reasons.nth(1)).toContainText("Images skipped under load 12");
  // The value in effect, not the whole-server text's.
  await expect(reasons.nth(1)).toContainText("Now: ImageMaxRewritesAtOnce 4.");
  // A fix that is a setting comes as a configuration line for each web server.
  const fix = page.getByTestId("reason-load");
  await expect(fix.getByRole("tab")).toHaveText(["Apache", "nginx", "IIS"]);
  // No saving to be had is not a reason to act.
  await expect(page.getByTestId("savings-reasons-good")).toHaveText(
    /Nothing to do \(already good\): Recompressed image was not smaller: 4/,
  );
  // The card is its own, with its title.
  await expect(page.getByTestId("holding-back-card").getByRole("heading", { level: 2 })).toHaveText("What is holding savings back");
});

test("a link to a reason opens Savings at its row", async ({ page }) => {
  const golden = JSON.parse(F.STATS_JSON_GLOBAL_BYTES);
  const variables = { ...golden.variables, css_filter_parse_failures: 7 };
  await mockAdmin(page, "pagespeed_global_admin", {
    ...goldenReplies(),
    stats_json: () => F.ok({ ...golden, variables: { ...variables, process_start_ms: Date.now() - 26 * 3_600_000 } }),
  });
  await page.setViewportSize({ width: 1280, height: 720 });
  await openConsole(page, "pagespeed_global_admin", "#/savings?section=holding-back&reason=css-parse");
  const row = page.getByTestId("reason-css-parse");
  await expect(row).toContainText("CSS that could not be parsed 7");
  await expect(row).toContainText("Logs lists the files.");
  await expect(row).toBeInViewport();
  // The section's heading has the focus: a keyboard user goes on from the card, not the top.
  await expect(page.locator("#savings-holding-back-heading")).toBeFocused();
  // "Which resources" opens the module log on the files' message.
  await expect(row.getByRole("link", { name: "Which resources" })).toHaveAttribute(
    "href",
    "#/logs?source=module&level=warning&q=CSS%20parsing%20error",
  );
});

test("says nothing about reasons while the web server warms up", async ({ page }) => {
  const golden = JSON.parse(F.STATS_JSON_GLOBAL_BYTES);
  await mockAdmin(page, "pagespeed_global_admin", {
    ...goldenReplies(),
    stats_json: () =>
      F.ok({
        ...golden,
        variables: { ...golden.variables, resource_url_domain_rejections: 96, process_start_ms: Date.now() - 3 * 60_000 },
      }),
  });
  await openConsole(page, "pagespeed_global_admin", "#/savings");
  await openCounted(page);
  await expect(page.getByTestId("savings-module-card")).toBeVisible();
  await expect(page.getByTestId("since-module").getByTestId("warming-pill")).toBeVisible();
  await expect(page.getByTestId("savings-reasons")).toHaveCount(0);
  await expect(page.getByText("Not optimized, by reason")).toHaveCount(0);
});

// ── Delivered savings ───────────────────────────────────────────────

const DELIVERED = {
  stats_json: F.statsDelivered(26 * 3_600_000),
  "v1/daemon/health": HEALTH_OK,
  "v1/daemon/stats": DAEMON_STATS,
} as const;

test("minutes after a start, every table on Savings says too early instead of a percentage", async ({ page }) => {
  await mockAdmin(page, "pagespeed_global_admin", {
    ...DELIVERED,
    stats_json: F.statsDelivered(3 * 60_000),
    "v1/daemon/stats": F.optStatsStarted(3 * 60_000),
  });
  await openConsole(page, "pagespeed_global_admin", "#/savings");
  await expect(page.getByTestId("since-delivered").getByTestId("warming-pill")).toBeVisible();
  for (const id of ["savings-cache-table", "files-answered-table", "savings-optimizer-table"]) {
    const table = page.getByTestId(id);
    await expect(table, id).toBeVisible();
    await expect(table, id).toContainText("too early for figures");
    await expect(table, id).not.toContainText("%");
  }
  for (const id of ["savings-optimizer-optimization", "savings-optimizer-compression"]) {
    await expect(page.getByTestId(id).filter({ hasText: "%" }), id).toHaveCount(0);
  }
});

test("the bars are decorative: their column is hidden from assistive technology, and on a phone the legend goes with them", async ({ page }) => {
  await mockAdmin(page, "pagespeed_global_admin", DELIVERED);
  await openConsole(page, "pagespeed_global_admin", "#/savings");
  const table = page.getByTestId("savings-cache-table");
  await expect(table.locator("th.graphic")).toHaveAttribute("aria-hidden", "true");
  // Every row has as many cells as there are headers left for assistive technology.
  await expect(table.getByRole("columnheader")).toHaveCount(5);
  const card = page.getByTestId("savings-cache-card");
  await expect(card.locator(".bytes-legend")).toBeVisible();
  await page.setViewportSize({ width: 390, height: 844 });
  await expect(table.locator("td.graphic").first()).toBeHidden();
  await expect(card.locator(".bytes-legend")).toBeHidden();
});

test("delivered savings: per type, original, sent and how much smaller, for this server's own rewriting", async ({ page }) => {
  await mockAdmin(page, "pagespeed_global_admin", DELIVERED);
  await openConsole(page, "pagespeed_global_admin", "#/savings");

  const section = page.getByTestId("savings-how-much");
  await expect(section.getByRole("heading", { level: 2 })).toHaveText("How much");
  const card = page.getByTestId("savings-delivered-card");
  await expect(card.getByRole("heading", { name: /What visitors received/ })).toBeVisible();
  await expect(page.getByTestId("savings-delivered-intro")).toHaveText(
    "Counted on responses this web server sent as an optimized copy. Responses answered by a browser cache or a CDN are not counted.",
  );
  // First on the page: what visitors received comes before the optimizer's own count.
  const cardTop = (await card.boundingBox())?.y ?? Number.NaN;
  const optimizerTop = (await page.getByTestId("savings-optimizer-card").boundingBox())?.y ?? Number.NaN;
  expect(cardTop).toBeLessThan(optimizerTop);

  const own = page.getByTestId("savings-delivered-module");
  await expect(own.locator("dt")).toHaveText("Saved by the module");
  // The definition is on the page as text, for keyboard and touch readers too.
  await expect(page.getByTestId("savings-delivered-module-definition")).toHaveText(
    "Bytes not sent because the module rewrote the resource. Counted on GET requests answered with status 200, Range requests excluded.",
  );
  // The headline row: the share smaller leads, the bytes saved of the original under it.
  await expect(page.getByTestId("savings-delivered-module-total")).toContainText("68% smaller");
  await expect(page.getByTestId("savings-delivered-module-total").locator(".detail")).toHaveText("38.5 MB of 57.0 MB");
  const table = page.getByRole("table", { name: "Saved by the module, by type" });
  await expect(table.getByRole("columnheader")).toHaveText(["Type", "Original", "Sent", "Saved", "Smaller by"]);
  await expect(table.getByRole("row", { name: /Images/ }).getByRole("cell")).toHaveText(["46.0 MB", "11.3 MB", "34.7 MB", "75%"]);
  await expect(table.getByRole("row", { name: /CSS/ }).getByRole("cell")).toHaveText(["2.29 MB", "1.79 MB", "516 KB", "22%"]);
  await expect(table.getByRole("row", { name: /JavaScript/ }).getByRole("cell")).toHaveText(["8.70 MB", "5.39 MB", "3.31 MB", "38%"]);
  await expect(page.getByTestId("savings-delivered-module-basis")).toHaveText("Sizes before compression.");
  await expect(page.getByTestId("since-delivered")).toContainText("Since the web server started 1 d 2 h ago");
  await expect(card.getByTestId("warming-pill")).toHaveCount(0);
  await expect(page.getByTestId("savings-requests-avoided")).toHaveText(
    /^Requests avoided: 1,204 images inlined · 310 stylesheets inlined · 37 stylesheet requests combined away · 1 script request combined away/,
  );
});

test("delivered savings: the optimizer's cache has its own headline row and its own card, in bytes", async ({ page }) => {
  await mockAdmin(page, "pagespeed_global_admin", DELIVERED);
  await openConsole(page, "pagespeed_global_admin", "#/savings");

  const row = page.getByTestId("savings-delivered-optimizer-cache");
  await expect(row.locator("dt")).toHaveText("Saved by the optimizer's cache");
  await expect(page.getByTestId("savings-delivered-optimizer-cache-definition")).toHaveText(
    "Bytes saved on CSS, JavaScript and image responses that were sent as an optimized copy from the optimizer's cache.",
  );
  await expect(page.getByTestId("savings-delivered-optimizer-cache-total")).toContainText("64% smaller");
  await expect(page.getByTestId("savings-delivered-optimizer-cache-total").locator(".detail")).toHaveText("4.08 MB of 6.39 MB");

  // Card 1: the module's own byte pairs, two parts a bar, no responses column.
  const card = page.getByTestId("savings-cache-card");
  await expect(card.getByRole("heading", { level: 3 })).toHaveText(/^Saved by the optimizer's cache/);
  await expect(card).toHaveAttribute("data-source", "module");
  await expect(card).toHaveAttribute("data-window", "since the web server started 1 d 2 h ago");
  const table = page.getByRole("table", { name: "Saved by the optimizer's cache, by type" });
  await expect(table.getByRole("columnheader", { name: "Responses" })).toHaveCount(0);
  await expect(table.getByRole("row", { name: /Images/ }).getByRole("cell")).toHaveText(["6.00 MB", "1.98 MB", "4.02 MB", "67%"]);
  // A type with nothing sent has no row; the total row sums the others.
  await expect(table.getByRole("row", { name: /JavaScript/ })).toHaveCount(0);
  await expect(table.getByRole("row", { name: /Total/ }).getByRole("cell")).toHaveText(["6.39 MB", "2.31 MB", "4.08 MB", "64%"]);
  await expect(page.getByTestId("savings-cache-table-image").locator(".bar-fill")).toHaveCount(2);
  await expect(page.getByTestId("savings-cache-basis")).toHaveText(
    "Original is the origin's file in the same compression as the copy that was sent, so compression is not counted here. " +
      "Only complete responses with an optimized copy are counted.",
  );
  await expect(card).toContainText("Bars are not on one scale: each is 100% of its own original.");
  // Neither family's total holds the other's bytes (38.5 MB + 4.08 MB would read 42.6 MB).
  await expect(page.getByTestId("savings-how-much")).not.toContainText("42.6 MB");
  // The optimizer's own count is another read on another clock, and never borrows the headline's names.
  const optimizer = page.getByTestId("savings-optimizer-card");
  await expect(optimizer).toHaveAttribute("data-source", "optimizer");
  await expect(optimizer).not.toContainText("Saved by the optimizer's cache");
  await expect(optimizer).not.toContainText("Saved by the module");
});

test("the rewrite-time figures are labelled for what they are, not as delivered savings", async ({ page }) => {
  await mockAdmin(page, "pagespeed_global_admin", DELIVERED);
  await openConsole(page, "pagespeed_global_admin", "#/savings");
  await openCounted(page);
  const card = page.getByTestId("savings-module-card");
  await expect(card.getByRole("heading", { name: /Rewrite-time savings/ })).toBeVisible();
  await expect(page.getByTestId("savings-module-note")).toContainText("A work counter, not a visitor figure.");
  // Inline scripts are minified on every page view: the note never claims "once per resource" for them.
  await expect(page.getByTestId("savings-module-note")).toContainText("counted when first optimized");
  await expect(page.getByTestId("savings-module-note")).toContainText("Inline scripts are minified again on every page view");
  await expect(page.getByTestId("savings-module-note")).not.toContainText("once per resource");
  await expect(card).not.toContainText("delivery");
});

test("the rewrite-time note keeps the space before its inline-scripts sentence", async ({ page }) => {
  await mockAdmin(page, "pagespeed_global_admin", {
    ...DELIVERED,
    stats_json: F.statsDelivered(26 * 3_600_000, {
      javascript_inline_total_bytes_saved: 300,
      javascript_inline_total_original_bytes: 900,
    }),
  });
  await openConsole(page, "pagespeed_global_admin", "#/savings");
  await expect(page.getByTestId("savings-module-note")).toContainText(
    "so their figure grows with traffic. Here inline scripts have their own row.",
  );
});

test("right after a restart: empty counters read as nothing sent yet, never as 0% saved", async ({ page }) => {
  await mockAdmin(page, "pagespeed_global_admin", {
    stats_json: F.STATS_JUST_RESTARTED,
    "v1/daemon/health": HEALTH_OK,
    "v1/daemon/stats": DAEMON_STATS_EMPTY,
  });
  await openConsole(page, "pagespeed_global_admin", "#/savings");

  const card = page.getByTestId("savings-delivered-card");
  await expect(page.getByTestId("savings-delivered-module-empty")).toContainText("No optimized image, stylesheet or script sent yet.");
  await expect(page.getByTestId("savings-delivered-module-empty")).toContainText("start again from zero when the web server restarts or reloads");
  await expect(page.getByTestId("savings-delivered-optimizer-cache-empty")).toHaveText("Nothing sent from the optimizer's cache yet.");
  await expect(card.getByRole("table")).toHaveCount(0);
  await expect(page.getByTestId("savings-delivered-module-total")).toHaveCount(0);
  await expect(card).not.toContainText("%");
  await expect(card).not.toContainText("NaN");
  await expect(card).not.toContainText("Infinity");
  await expect(card).not.toContainText("0 B");
  await expect(page.getByTestId("since-delivered")).toContainText("Since the web server started 2 min ago");
  await expect(page.getByTestId("since-delivered").getByTestId("warming-pill")).toContainText("too early for figures");
});

test("minutes after a restart, with the first responses sent: the sizes show, the share waits", async ({ page }) => {
  await mockAdmin(page, "pagespeed_global_admin", {
    stats_json: F.statsDelivered(3 * 60_000, {
      ...F.DELIVERED_ZERO,
      image_served_original_bytes: 241_260,
      image_served_optimized_bytes: 5_416,
    }),
    "v1/daemon/health": HEALTH_OK,
    "v1/daemon/stats": DAEMON_STATS,
  });
  await openConsole(page, "pagespeed_global_admin", "#/savings");
  const total = page.getByTestId("savings-delivered-module-total");
  await expect(total).toContainText("Too early for figures");
  await expect(total.locator(".detail")).toHaveText("230 KB of 236 KB");
  await expect(total).not.toContainText("%");
  const table = page.getByRole("table", { name: "Saved by the module, by type" });
  await expect(table.getByRole("row", { name: /Images/ }).getByRole("cell")).toHaveText(["236 KB", "5.29 KB", "230 KB", "too early"]);
  await expect(table.getByRole("row", { name: /CSS/ }).getByRole("cell")).toHaveText(["—", "—", "—", "none sent yet"]);
  await expect(page.getByTestId("since-delivered").getByTestId("warming-pill")).toBeVisible();
});

test("a negative saving is shown signed: optimized responses larger than their originals", async ({ page }) => {
  await mockAdmin(page, "pagespeed_global_admin", {
    stats_json: F.statsDelivered(26 * 3_600_000, {
      javascript_served_original_bytes: 100_000,
      javascript_served_optimized_bytes: 104_096,
    }),
    "v1/daemon/health": HEALTH_OK,
    "v1/daemon/stats": DAEMON_STATS,
  });
  await openConsole(page, "pagespeed_global_admin", "#/savings");
  const table = page.getByRole("table", { name: "Saved by the module, by type" });
  await expect(table.getByRole("row", { name: /JavaScript/ }).getByRole("cell")).toHaveText(["97.7 KB", "102 KB", "−4.00 KB", "4% larger"]);
  await expect(page.getByTestId("savings-delivered-module-larger")).toContainText("negative saving");
  // The other types keep their savings; the total is the signed sum.
  await expect(page.getByTestId("savings-delivered-module-total")).toContainText("35.2 MB");
  // The other family is not touched by it.
  await expect(page.getByTestId("savings-delivered-optimizer-cache-larger")).toHaveCount(0);
});

test("a family larger overall: the headline is negative, never clamped to no savings", async ({ page }) => {
  await mockAdmin(page, "pagespeed_global_admin", {
    stats_json: F.statsDelivered(26 * 3_600_000, {
      ...F.DELIVERED_ZERO,
      css_served_original_bytes: 10_000,
      css_served_optimized_bytes: 12_048,
    }),
    "v1/daemon/health": HEALTH_OK,
    "v1/daemon/stats": DAEMON_STATS,
  });
  await openConsole(page, "pagespeed_global_admin", "#/savings");
  const total = page.getByTestId("savings-delivered-module-total");
  await expect(total).toContainText("20% larger");
  await expect(total.locator(".detail")).toHaveText("−2.00 KB of 9.77 KB");
});

test("with a statistics log: the figures over the history it holds, across a restart", async ({ page }) => {
  await mockAdmin(page, "pagespeed_global_admin", { ...DELIVERED, graphs: F.graphsDeliveredHistory() });
  await openConsole(page, "pagespeed_global_admin", "#/savings");
  const history = page.getByTestId("savings-delivered-window");
  await expect(history.getByRole("heading")).toHaveText("9 h of recorded history");
  await expect(page.getByTestId("savings-delivered-window-module")).toHaveText(
    "Saved by the module: CSS 25% smaller (488 KB → 366 KB) · Images 75% smaller (3.05 MB → 781 KB)",
  );
  await expect(page.getByTestId("savings-delivered-window-optimizer-cache")).toHaveText(
    "Saved by the optimizer's cache: Images 67% smaller (586 KB → 195 KB)",
  );
  await expect(page.getByTestId("savings-delivered-no-log")).toHaveCount(0);
});

test("the history span is rounded to the nearest unit and says so: 1 h 39 min is about 1 h 40 min", async ({ page }) => {
  const reply = F.graphsDeliveredHistory();
  const now = Date.now();
  (reply.body as { timestamps: number[] }).timestamps = [now - 99 * 60_000, now - 66 * 60_000, now - 33 * 60_000, now];
  await mockAdmin(page, "pagespeed_global_admin", { ...DELIVERED, graphs: reply });
  await openConsole(page, "pagespeed_global_admin", "#/savings");
  await expect(page.getByTestId("savings-delivered-window").getByRole("heading")).toHaveText(
    "About 1 h 40 min of recorded history",
  );
});

test("a failed history read says the chart starts now, and the figures stay", async ({ page }) => {
  await mockAdmin(page, "pagespeed_global_admin", { ...DELIVERED, graphs: { status: 500, body: { error: "boom" } } });
  await openConsole(page, "pagespeed_global_admin", "#/savings");
  await expect(page.getByTestId("savings-chart-history-failed")).toHaveText(
    "The logged history could not be read, so the chart starts now.",
  );
  await expect(page.getByTestId("savings-delivered-card")).toBeVisible();
  await expect(page.getByTestId("refresh-notice")).toHaveCount(0);
});

test("a busy history read is no answer yet: no failure line, and the next poll reads it", async ({ page }) => {
  const history = F.graphsDeliveredHistory();
  const mock = await mockAdmin(page, "pagespeed_global_admin", {
    ...DELIVERED,
    graphs: (n: number) => (n === 0 ? { status: 429, body: { error: "busy" } } : history),
  });
  await openConsole(page, "pagespeed_global_admin", "#/savings");
  await expect.poll(() => mock.calls("graphs"), { timeout: 15_000 }).toBe(2);
  await expect(page.getByTestId("savings-delivered-window")).toBeVisible();
  await expect(page.getByTestId("savings-chart-history-failed")).toHaveCount(0);
});

// The history read runs beside the poll, so it answers after the card has
// painted. While that first read is in flight the card holds the history's
// space; once it has answered, the stand-in is gone.
/**
 * A log whose history covers the types counted since the restart (as a log
 * that runs through the restart does): JavaScript for this server, CSS for
 * the optimizer's cache, on top of graphsDeliveredHistory's.
 */
const historyOfTheSameTypes = (): Reply => {
  const reply = F.graphsDeliveredHistory();
  const variables = (reply.body as { variables: Record<string, number[]> }).variables;
  variables.javascript_served_original_bytes = [0, 500_000, 0, 200_000];
  variables.javascript_served_optimized_bytes = [0, 300_000, 0, 120_000];
  variables.ipro_daemon_served_css_original_bytes = [0, 0, 0, 90_000];
  variables.ipro_daemon_served_css_optimized_bytes = [0, 0, 0, 60_000];
  return reply;
};

for (const width of [1280, 390]) {
  test(`at ${width} px the card grows by at most a line when a recorded history arrives`, async ({ page }) => {
    await page.setViewportSize({ width, height: 900 });
    await mockAdmin(page, "pagespeed_global_admin", { ...DELIVERED, graphs: historyOfTheSameTypes() }, { delayMs: { graphs: 1_500 } });
    await openConsole(page, "pagespeed_global_admin", "#/savings");
    const card = page.getByTestId("savings-delivered-card");
    await expect(page.getByTestId("savings-delivered-module-total")).toContainText("38.5 MB");
    const before = await card.boundingBox();
    // Measured while the read is still held, with the space reserved.
    await expect(page.getByTestId("savings-delivered-window")).toHaveCount(0);
    await expect(page.getByTestId("savings-delivered-history-reserve")).toHaveCount(1);
    await expect(page.getByTestId("savings-delivered-window")).toBeVisible();
    await expect(page.getByTestId("savings-delivered-history-reserve")).toHaveCount(0);
    const after = await card.boundingBox();
    expect(before).not.toBeNull();
    expect(after).not.toBeNull();
    expect(Math.abs(after!.height - before!.height)).toBeLessThanOrEqual(28);
    // Nothing of the reserved space is part of the card's text.
    await expect(card.getByText(/of recorded history/)).toHaveCount(1);
  });
}

/** The slot's height less the margin boxes of what it shows: 0 when nothing is held. */
async function heldSpace(page: import("@playwright/test").Page): Promise<number> {
  return page.getByTestId("savings-delivered-history-slot").evaluate((slot) => {
    let shown = 0;
    for (const child of Array.from(slot.children)) {
      const style = getComputedStyle(child);
      shown = Math.max(
        shown,
        child.getBoundingClientRect().height + parseFloat(style.marginTop) + parseFloat(style.marginBottom),
      );
    }
    return slot.getBoundingClientRect().height - shown;
  });
}

const oneSample = (): Reply =>
  F.ok({
    timestamps: [Date.now()],
    variables: { image_served_original_bytes: [1_000_000], image_served_optimized_bytes: [250_000] },
  });

for (const [name, graphs, shows] of [
  ["a failed read (500)", F.MODULE_FAILURE, null],
  ["a network error", NETWORK_ERROR, null],
  ["a log of one sample", oneSample(), null],
  ["statistics logging off (404)", F.GRAPHS_LOGGING_OFF, "savings-delivered-no-log"],
] as const) {
  test(`after ${name} the card holds no space for the history`, async ({ page }) => {
    const admin = await mockAdmin(page, "pagespeed_global_admin", { ...DELIVERED, graphs }, { delayMs: { graphs: 500 } });
    await openConsole(page, "pagespeed_global_admin", "#/savings");
    await expect(page.getByTestId("savings-delivered-module-total")).toContainText("38.5 MB");
    await expect.poll(() => admin.calls("graphs")).toBeGreaterThan(0);
    await expect(page.getByTestId("savings-delivered-history-reserve")).toHaveCount(0);
    await expect(page.getByTestId("savings-delivered-window")).toHaveCount(0);
    if (shows) await expect(page.getByTestId(shows)).toBeVisible();
    else await expect(page.getByTestId("savings-delivered-history-slot")).toHaveJSProperty("childElementCount", 0);
    expect(await heldSpace(page)).toBeLessThanOrEqual(0.5);
  });
}

test("statistics logging off (the default): the card says how to get a history, naming both settings", async ({ page }) => {
  // What the module answers while it writes no statistics log.
  await mockAdmin(page, "pagespeed_global_admin", { ...DELIVERED, graphs: F.GRAPHS_LOGGING_OFF });
  await openConsole(page, "pagespeed_global_admin", "#/savings");
  const hint = page.getByTestId("savings-delivered-no-log");
  await expect(hint).toContainText("statistics logging is off or has not written yet");
  await expect(hint.locator("code")).toHaveText(["StatisticsLogging on", "LogDir"]);
  await expect(page.getByTestId("savings-delivered-window")).toHaveCount(0);
  // The delivered figures themselves do not depend on the log.
  await expect(page.getByTestId("savings-delivered-module-total")).toContainText("38.5 MB");
});

test("a log that has not written yet gets the same hint; a server without the graphs endpoint gets none", async ({ page }) => {
  await mockAdmin(page, "pagespeed_global_admin", { ...DELIVERED, graphs: F.ok({}) });
  await openConsole(page, "pagespeed_global_admin", "#/savings");
  await expect(page.getByTestId("savings-delivered-no-log")).toContainText("StatisticsLogging on");
  await expect(page.getByTestId("savings-delivered-window")).toHaveCount(0);

  // No graphs leaf at all (another 404 than the logger's): nothing to turn on, so nothing is said.
  const other = await page.context().newPage();
  await mockAdmin(other, "pagespeed_global_admin", DELIVERED);
  await openConsole(other, "pagespeed_global_admin", "#/savings");
  await expect(other.getByTestId("savings-delivered-module-total")).toBeVisible();
  await expect(other.getByTestId("savings-delivered-no-log")).toHaveCount(0);
  await expect(other.getByTestId("savings-delivered-window")).toHaveCount(0);
});

test("a module that does not count delivered sizes says so, and keeps its rewrite-time figures", async ({ page }) => {
  await mockAdmin(page, "pagespeed_global_admin", HEALTHY);
  await openConsole(page, "pagespeed_global_admin", "#/savings");
  await expect(page.getByTestId("savings-delivered-module-unreported")).toHaveText("Saved by the module: this module version does not count it.");
  // One line at the foot instead of a card.
  await expect(page.getByTestId("savings-delivered-card")).toHaveCount(0);
  await expect(page.getByTestId("savings-cache-card")).toHaveCount(0);
  await expect(page.getByTestId("savings-delivered-optimizer-cache-unreported")).toBeVisible();
  await expect(page.getByTestId("savings-module-total")).toContainText("12.3 MB");
});

test("the chart draws what was saved in delivery next to the two other figures", async ({ page }) => {
  await mockAdmin(page, "pagespeed_global_admin", DELIVERED);
  await openConsole(page, "pagespeed_global_admin", "#/savings");
  const legend = page.getByTestId("savings-chart-legend");
  await expect(legend).toContainText("Saved by the module", { timeout: 15_000 });
  await expect(legend).toContainText("Rewrite-time savings");
});

test("the chart's delivered line goes below zero while responses go out larger, instead of breaking", async ({ page }) => {
  // Each poll adds 1,000 original bytes and 3,000 sent: the saving shrinks by 2,000 bytes per sample.
  await mockAdmin(page, "pagespeed_global_admin", {
    ...DELIVERED,
    stats_json: F.statsDelivered(26 * 3_600_000, (call) => ({
      ...F.DELIVERED_ZERO,
      css_served_original_bytes: 50_000 + 1_000 * call,
      css_served_optimized_bytes: 10_000 + 3_000 * call,
    })),
  });
  await openConsole(page, "pagespeed_global_admin", "#/savings");
  const item = page.getByTestId("savings-chart-legend").locator(".chart-legend-item").filter({ hasText: "Saved by the module" });
  await expect(item.locator(".legend-value")).toHaveText(/^−[0-9.]+ (B|KB)\/s$/, { timeout: 20_000 });
});

test("phone: the delivered tables scroll inside their own region, the page does not scroll sideways", async ({ page }) => {
  await page.setViewportSize({ width: 390, height: 844 });
  await mockAdmin(page, "pagespeed_global_admin", DELIVERED);
  await openConsole(page, "pagespeed_global_admin", "#/savings");
  await expect(page.getByTestId("savings-delivered-module-total")).toBeVisible();
  const overflow = await page.evaluate(() => document.documentElement.scrollWidth - document.documentElement.clientWidth);
  expect(overflow).toBeLessThanOrEqual(0);
  // Named and reachable by keyboard, like the console's other wide tables.
  const region = page.getByRole("region", { name: "Sizes, Saved by the module" });
  await expect(region).toHaveAttribute("tabindex", "0");
});

test("no optimizer connected: the optimizer-cache family says it stays empty, not that nothing came yet", async ({ page }) => {
  await mockAdmin(page, "pagespeed_global_admin", {
    stats_json: F.statsDelivered(26 * 3_600_000, {
      ipro_daemon_served_image_original_bytes: 0,
      ipro_daemon_served_image_optimized_bytes: 0,
      ipro_daemon_served_css_original_bytes: 0,
      ipro_daemon_served_css_optimized_bytes: 0,
    }),
    "v1/daemon/health": NOT_CONFIGURED,
    "v1/daemon/stats": NOT_CONFIGURED,
  });
  await openConsole(page, "pagespeed_global_admin", "#/savings");
  const empty = page.getByTestId("savings-delivered-optimizer-cache-empty");
  await expect(empty).toHaveText(
    "No optimizer is configured on this server, so nothing is answered from the optimizer's cache and this stays empty.",
  );
  await expect(empty).not.toContainText("yet");
  // The server's own family is unaffected.
  await expect(page.getByTestId("savings-delivered-module-total")).toContainText("38.5 MB");
});

test("with the optimizer's split, optimization and compression are tiles of their own, and each bar sums to its original", async ({ page }) => {
  // CSS served compressed, almost nothing saved by optimizing it.
  const daemon = F.DAEMON_STATS.body as Record<string, unknown>;
  const stats = {
    ...daemon,
    serve_savings: {
      css: {
        hits: 100,
        original_bytes: 10_000_000,
        optimized_bytes: 2_000_000,
        split: { original_bytes: 10_000_000, compressed_original_bytes: 2_010_000, optimized_bytes: 2_000_000 },
      },
    },
  };
  await mockAdmin(page, "pagespeed_global_admin", {
    stats_json: F.STATS_GLOBAL,
    "v1/daemon/health": HEALTH_OK,
    "v1/daemon/stats": { status: 200, body: stats },
  });
  await openConsole(page, "pagespeed_global_admin", "#/savings");
  const card = page.getByTestId("savings-optimizer-card");
  await expect(page.getByTestId("savings-optimizer-total")).toContainText("80% smaller");
  await expect(page.getByTestId("savings-optimizer-total").locator(".detail")).toHaveText("7.63 MB of 9.54 MB");
  await expect(page.getByTestId("savings-optimizer-optimization")).toContainText("9.77 KB");
  await expect(page.getByTestId("savings-optimizer-optimization")).toContainText(/under 1% of [\d.,]+ [KMG]?B saved/);
  await expect(page.getByTestId("savings-optimizer-compression")).toContainText("7.62 MB");
  await expect(page.getByTestId("savings-optimizer-compression")).toContainText("Stored gzip or brotli copies sent instead of uncompressed ones.");
  // No bar in a tile.
  await expect(card.locator(".tiles .bar-fill")).toHaveCount(0);
  // Three parts a bar: sent, saved by optimization, saved by compression; the table holds the figures.
  await expect(card.locator(".bytes-legend")).toHaveText(/Sent\s*Saved by optimization\s*Saved by compression/);
  await expect(page.getByTestId("savings-optimizer-table-css").locator(".bar-fill")).toHaveCount(3);
  const total = page.getByRole("table", { name: "Counted by the optimizer, by type" }).getByRole("row", { name: /Total/ });
  await expect(total.getByRole("cell")).toHaveText(["9.54 MB", "1.91 MB", "7.63 MB", "80%"]);
  await expect(page.getByTestId("savings-optimizer-coverage")).toHaveCount(0);
  await expect(page.getByTestId("savings-optimizer-basis")).toHaveText(
    "Original is the file as the origin has it, uncompressed, so compression counts as saving. " +
      "A site that already compresses its responses would have saved part of this without the optimizer.",
  );
  await openConsole(page, "pagespeed_global_admin", "#/overview");
  const tile = page.getByTestId("tile-cache");
  await expect(tile.getByRole("heading", { name: "Saved by optimization" })).toBeVisible();
  await expect(tile.getByTestId("overview-lead-figure")).toHaveText("9.77 KB");
  await expect(tile.getByTestId("lead-compression")).toContainText("Saved by compression: 7.62 MB");
  await expect(page.getByTestId("health-summary")).toContainText("9.77 KB saved by optimization, and 7.62 MB by compression");
});

test("a split that covers part of the bytes says how much, and its rows are the split's own", async ({ page }) => {
  const daemon = F.DAEMON_STATS.body as Record<string, unknown>;
  const stats = {
    ...daemon,
    serve_savings: {
      css: {
        hits: 100,
        original_bytes: 10_000_000,
        optimized_bytes: 2_000_000,
        // 95% of the bytes split.
        split: { original_bytes: 9_500_000, compressed_original_bytes: 1_910_000, optimized_bytes: 1_900_000 },
      },
    },
  };
  await mockAdmin(page, "pagespeed_global_admin", {
    stats_json: F.STATS_GLOBAL,
    "v1/daemon/health": HEALTH_OK,
    "v1/daemon/stats": { status: 200, body: stats },
  });
  await openConsole(page, "pagespeed_global_admin", "#/savings");
  await expect(page.getByTestId("savings-optimizer-optimization")).toContainText("9.77 KB");
  await expect(page.getByTestId("savings-optimizer-compression")).toContainText("7.24 MB");
  await expect(page.getByTestId("savings-optimizer-coverage")).toHaveText("Split known for 95% of these bytes.");
  const css = page.getByRole("table", { name: "Counted by the optimizer, by type" }).getByRole("row", { name: /^CSS/ });
  await expect(css.getByRole("cell")).toHaveText(["9.06 MB", "1.81 MB", "7.25 MB", "80%"]);
});

test("an optimizer that does not split draws two parts and says it does not split", async ({ page }) => {
  await mockAdmin(page, "pagespeed_global_admin", HEALTHY);
  await openConsole(page, "pagespeed_global_admin", "#/savings");
  await expect(page.getByTestId("savings-optimizer-unsplit")).toHaveText(
    "This optimizer version does not split its savings into compression and optimization.",
  );
  await expect(page.getByTestId("savings-optimizer-optimization")).toHaveCount(0);
  await expect(page.getByTestId("savings-optimizer-card").locator(".bytes-legend")).toHaveText(/^\s*Sent\s*Saved\s*$/);
});

test("the request classes are a table of the optimizer's count, on its clock", async ({ page }) => {
  const golden = JSON.parse(F.OPT_STATS_PAGE_BYTES) as Record<string, unknown>;
  await mockAdmin(page, "pagespeed_global_admin", {
    ...goldenReplies(),
    "v1/daemon/stats": F.ok({
      ...golden,
      serve_classes: { optimized: 140, original_pending: 12, original_declined: 3, original_cold: 85, original_skew: 2 },
    }),
  });
  await openConsole(page, "pagespeed_global_admin", "#/savings");
  const card = page.getByTestId("savings-optimizer-card");
  const table = card.getByTestId("savings-request-classes");
  await expect(table).toHaveAccessibleName(
    "How the module classified requests at the optimizer's cache (counted in the optimizer's statistics, since the optimizer started)",
  );
  await expect(table.getByRole("rowheader")).toHaveText([
    "Optimized copy sent",
    "No optimized copy to send yet, or none will be made",
    "Entry not used on purpose (stored HTML pages, responses whose headers cannot be reproduced, cross-origin requests)",
    "Nothing stored for this URL",
    "Version mismatch",
  ]);
  await expect(table.getByRole("cell")).toHaveText(["140", "12", "3", "85", "2"]);
});

test("every card with a window names one read, and the reads differ where the clocks do", async ({ page }) => {
  await mockAdmin(page, "pagespeed_global_admin", DELIVERED);
  await openConsole(page, "pagespeed_global_admin", "#/savings");
  await expect(page.getByTestId("savings-cache-card")).toBeVisible();
  const cards = await page.locator("main [data-window]").evaluateAll((els) =>
    els.map((el) => ({ id: el.getAttribute("data-testid"), source: el.getAttribute("data-source"), window: el.getAttribute("data-window") })),
  );
  expect(cards.length).toBeGreaterThanOrEqual(3);
  for (const c of cards) {
    expect(["module", "optimizer"], `${c.id}`).toContain(c.source);
    expect(c.window, `${c.id}`).toMatch(c.source === "module" ? /^since the web server / : /^since the optimizer /);
  }
  const source = (id: string) => cards.find((c) => c.id === id)?.source;
  expect(source("savings-cache-card")).not.toBe(source("savings-optimizer-card"));
});


// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.

// The HTML cache page's "How an HTML page is answered": the flow where its
// container is wide enough for every label, the same figures as bars below
// that, and the timing table under both. Self-contained
// (support/mock-admin.ts); run after build.sh.

import { expect, test, type Page } from "@playwright/test";
import * as F from "./support/fixtures";
import { mockAdmin, openConsole } from "./support/mock-admin";

test.use({ locale: "en-US", timezoneId: "UTC" });

const SERVE_CACHED = "Version: 15: on\n\nOptions\n  DaemonHtmlCache (dhc)   serve-cached-html\n";

/** A histogram with pages at 5 ms, at 50 ms and at 150 ms. */
function hist(name: string, fast: number, mid = 0, slow = 0) {
  const buckets = [
    ...(fast > 0 ? [{ start: 5_000, limit: 5_100, count: fast }] : []),
    ...(mid > 0 ? [{ start: 50_000, limit: 51_000, count: mid }] : []),
    ...(slow > 0 ? [{ start: 150_000, limit: 160_000, count: slow }] : []),
  ];
  return { name, count: fast + mid + slow, avg: 0, stddev: 0, min: 5_000, median: null, max: 155_000, p90: null, p95: null, p99: null, buckets };
}

/**
 * A busy server: 26,552 pages served from the cache, 18,558 looked up and
 * not served, 22,525 not eligible, 1,574 not looked up; one Markdown answer.
 * `scale` multiplies every count (100 gives seven-digit counts).
 */
function replies(scale = 1) {
  const k = (n: number) => n * scale;
  return {
    ...F.allReplies(),
    config: F.ok({ config: SERVE_CACHED, effective_config: SERVE_CACHED }),
    stats_json: F.ok({
      variables: {
        daemon_html_latency_since_ms: 1_789_990_000_000,
        daemon_html_evaluated: k(42_654),
        daemon_html_refused: k(29_464),
        daemon_html_stored: k(12_877),
        daemon_html_served_html: k(26_552),
        daemon_html_refused_cookie_request: k(20_000),
        daemon_html_refused_private: k(9_464),
        daemon_html_fallthrough_absent: k(18_000),
      },
      maxlength: 60,
      timestamp_ms: 1_790_000_000_000,
    }),
    histograms: F.ok({
      histograms: [
        hist("daemon_html_latency_served_agent_us", k(10_795), k(1_632), k(125)),
        hist("daemon_html_latency_served_browser_us", k(12_040), k(1_820), k(140)),
        hist("daemon_html_latency_miss_agent_us", k(5_520), k(560), k(1_920)),
        hist("daemon_html_latency_miss_browser_us", k(7_285), k(739), k(2_534)),
        hist("daemon_html_latency_ineligible_us", k(12_164), k(1_351), k(9_010)),
        hist("daemon_html_latency_uncached_us", k(693), k(314), k(567)),
        hist("daemon_html_latency_ineligible_agent_us", k(9_525)),
        hist("daemon_html_latency_ineligible_browser_us", k(13_000)),
        hist("daemon_html_latency_uncached_agent_us", k(574)),
        hist("daemon_html_latency_uncached_browser_us", k(1_000)),
        hist("daemon_html_latency_markdown_served_us", 1),
      ],
    }),
  };
}

async function open(page: Page, scale = 1) {
  await mockAdmin(page, "pagespeed_admin", replies(scale));
  await openConsole(page, "pagespeed_admin", "#/html-cache");
  await expect(page.getByRole("heading", { level: 1, name: "HTML cache (experimental)" })).toBeVisible();
  await expect(page.getByTestId("flow-pages")).toHaveAttribute("data-form", /^(flow|bars)$/);
}

/** Labels and heads of the flow that leave their column or touch a mark, and heads over a label. */
function flowProblems(page: Page): Promise<string[]> {
  return page.getByTestId("html-cache-flow").evaluate((flow) => {
    const origin = flow.getBoundingClientRect();
    const marks = [...flow.querySelectorAll(".flow-mark")].map((m) => m.getBoundingClientRect());
    const hits = (a: DOMRect, b: DOMRect) => a.left < b.right && b.left < a.right && a.top < b.bottom && b.top < a.bottom;
    const out: string[] = [];
    const labels = [...flow.querySelectorAll<HTMLElement>(".flow-label")];
    for (const label of labels) {
      const box = label.getBoundingClientRect();
      const minX = origin.left + Number(label.dataset.minX);
      const maxX = origin.left + Number(label.dataset.maxX);
      const name = label.textContent?.trim().replace(/\s+/g, " ") ?? "";
      if (box.left < minX - 0.5) out.push(`${name}: starts ${Math.round(minX - box.left)} px left of its column`);
      if (box.right > maxX + 0.5) out.push(`${name}: ends ${Math.round(box.right - maxX)} px past its room`);
      if (marks.some((m) => hits(box, m))) out.push(`${name}: over a mark`);
    }
    for (const head of flow.querySelectorAll<HTMLElement>(".flow-head")) {
      const box = head.getBoundingClientRect();
      if (marks.some((m) => hits(box, m))) out.push(`head ${head.textContent}: over a mark`);
      if (labels.some((l) => hits(box, l.getBoundingClientRect()))) out.push(`head ${head.textContent}: over a label`);
      // A head wraps inside its column; a word longer than the column would run out of it.
      if (head.scrollWidth > head.clientWidth + 0.5) out.push(`head ${head.textContent}: wider than its column`);
    }
    return out;
  });
}

/** The flow is shown with every label in its column and clear of the marks, or the bar form is shown. */
async function flowOrBars(page: Page, label: string) {
  const form = await page.getByTestId("flow-pages").getAttribute("data-form");
  if (form === "flow") {
    expect(await flowProblems(page), label).toEqual([]);
    await expect(page.getByTestId("html-cache-outcome-bar")).toHaveCount(0);
  } else {
    expect(form, label).toBe("bars");
    await expect(page.getByTestId("html-cache-flow")).toHaveCount(0);
    await expect(page.getByTestId("html-cache-outcome-bar")).toBeVisible();
    await expect(page.getByTestId("html-cache-source-bar")).toBeVisible();
    await expect(page.getByTestId("html-cache-stage")).toBeVisible();
  }
  // The timing table is under both forms, with three origin rows and no merged one.
  const timing = page.getByTestId("flow-timing");
  await expect(timing.locator("tbody tr[data-testid]")).toHaveCount(4);
  await expect(timing.getByRole("row", { name: /^From the origin\s*\d/ })).toHaveCount(0);
  return form;
}

test("at 1440 px the flow: four column heads, the four outcomes, where pages come from, one stage", async ({ page }) => {
  await page.setViewportSize({ width: 1440, height: 900 });
  await open(page);
  const flow = page.getByTestId("html-cache-flow");
  await expect(flow).toBeVisible();
  await expect(page.getByTestId("flow-pages")).toHaveAttribute("data-form", "flow");
  await expect(page.getByTestId("html-cache-outcomes").getByRole("heading", { level: 2 })).toHaveText("How an HTML page is answered");
  await expect(flow.locator(".flow-head")).toHaveText(["HTML pages answered", "What the HTML cache decided", "Page comes from", "Rewritten and sent"]);
  const label = (node: string) => flow.locator(`.flow-label[data-node="${node}"] .flow-line`);
  await expect(label("all")).toHaveText(["69,209"]);
  await expect(label("served")).toHaveText(["Served from the cache", "26,552 · 38%"]);
  await expect(label("miss")).toHaveText(["Looked up, not served", "18,558 · 27%"]);
  await expect(label("ineligible")).toHaveText(["Not eligible", "22,525 · 33%"]);
  await expect(label("uncached")).toHaveText(["Not looked up", "1,574 · 2%"]);
  await expect(label("copy")).toHaveText(["The stored copy: 26,552", "of the origin's page;", "the origin is not asked"]);
  await expect(label("origin")).toHaveText(["The origin: 42,657"]);
  await expect(label("rewrite")).toHaveText(["Rewritten by the module,", "then compressed and sent", "69,209 pages"]);
  // One image with a name and a description; the ribbons are hover targets, not tab stops.
  await expect(flow).toHaveAttribute("role", "img");
  await expect(flow).toHaveAttribute("aria-describedby", "html-cache-flow-text");
  await expect(flow).toHaveAttribute("aria-label", /^How an HTML page is answered: 69,209 HTML pages answered\. Served from the cache: 26,552; /);
  await expect(flow.locator("[tabindex]")).toHaveCount(0);
  await expect(flow.locator(".ribbon title").first()).toHaveText("Served from the cache: 26,552 pages (38%)");
  // The four outcome edges take the parts' classes, in order; the origin's way on is neutral.
  for (const [node, cls] of [["served", "part-1"], ["miss", "part-2"], ["ineligible", "part-3"], ["uncached", "part-4"]]) {
    await expect(flow.locator(`.flow-mark[data-node="${node}"]`).first()).toHaveClass(new RegExp(`\\b${cls}\\b`));
  }
  await expect(flow.locator('.flow-mark[data-node="origin"].part-origin')).toHaveCount(1);
  await expect(flow.locator('.flow-mark[data-node="rewrite"]')).toHaveCount(2);
  // No bars: the flow replaces them.
  await expect(page.getByTestId("html-cache-outcome-bar")).toHaveCount(0);
  await expect(page.getByTestId("html-cache-source-bar")).toHaveCount(0);
  expect(await flowProblems(page)).toEqual([]);
});

test("the timing table: the stored copy, then the three origin rows, never one merged figure", async ({ page }) => {
  await page.setViewportSize({ width: 1440, height: 900 });
  await open(page);
  const timing = page.getByTestId("flow-timing");
  await expect(page.getByRole("heading", { level: 3, name: "Request in to rewritten page out" })).toBeVisible();
  await expect(timing.locator("thead th")).toHaveText(["Page comes from", "Under 10 ms", "Under 100 ms", "Pages"]);
  const cells = (key: string) => page.getByTestId(`flow-timing-${key}`).locator("th, td");
  await expect(cells("served")).toHaveText(["From the stored copy", "86%", "99%", "26,552"]);
  await expect(timing.locator('th[scope="rowgroup"]')).toHaveText("From the origin");
  await expect(cells("miss")).toHaveText(["Looked up, not served", "69%", "76%", "18,558"]);
  await expect(cells("ineligible")).toHaveText(["Not eligible", "54%", "60%", "22,525"]);
  await expect(cells("uncached")).toHaveText(["Not looked up", "44%", "64%", "1,574"]);
  await expect(page.getByTestId("flow-timing-note")).toHaveText(
    "Each time includes the module's rewrite; for a page not served from the cache it also includes the wait for the origin. The shares are exact.",
  );
  await expect(page.getByTestId("flow-rewrite-note")).toHaveText(
    "A stored copy saves the wait for the origin, not the rewrite.",
  );
  await expect(page.getByTestId("flow-stored-note")).toHaveText(
    "12,877 pages were stored for next time (a page is stored again when its copy expires).",
  );
  await expect(page.getByTestId("html-cache-markdown-note")).toHaveText(
    "Not in these figures: 1 Markdown answer sent from the cache. It is sent as stored and is not rewritten.",
  );
  await expect(page.getByTestId("flow-population")).toHaveText("Complete HTML responses with status 200. Markdown answers are not counted.");
  // Nothing on the card claims a speed-up.
  await expect(page.getByTestId("html-cache-outcomes")).not.toContainText(/faster|speed-up/i);
});

test("the flow as text: one line per part, then the timing rows", async ({ page }) => {
  await page.setViewportSize({ width: 1440, height: 900 });
  await open(page);
  // The image's description is the same text, also while "Read as text" is closed.
  await expect(page.getByTestId("flow-text")).not.toHaveAttribute("open");
  await expect(page.getByTestId("html-cache-flow")).toHaveAccessibleDescription(
    /^69,209 HTML pages answered since 2026-09-21 \d\d:\d\d UTC[+−]\d\d:\d\d \(.+\)\. Served from the cache: 26,552 pages \(38%\)\. .+ Not looked up: 44% under 10 ms, 64% under 100 ms\.$/,
  );
  await page.getByTestId("flow-text").getByText("Read as text").click();
  await expect(page.getByTestId("flow-text-lines").locator("li")).toHaveText([
    /^69,209 HTML pages answered since 2026-09-21 \d\d:\d\d UTC[+−]\d\d:\d\d \(.+\)\.$/,
    "Served from the cache: 26,552 pages (38%). The stored copy of the origin's page, rewritten by the module.",
    "Looked up, not served: 18,558 pages (27%). No usable stored copy, or the lookup could not run. The origin answered.",
    "Not eligible: 22,525 pages (33%). The request was not eligible for the HTML cache: a cookie, a sign-in, a conditional or range request, or a URL or scope outside what the HTML cache handles.",
    "Not looked up: 1,574 pages (2%). Requests the cache never considers, for example methods other than GET or HEAD and pages on a host where the HTML cache is not set to serve.",
    "Page comes from the stored copy of the origin's page: 26,552; the origin is not asked. From the origin: 42,657.",
    "Rewritten by the module, then compressed and sent: 69,209 pages.",
    "Request in to rewritten page out. From the stored copy: 86% under 10 ms, 99% under 100 ms.",
    "From the origin. Looked up, not served: 69% under 10 ms, 76% under 100 ms. Not eligible: 54% under 10 ms, 60% under 100 ms. Not looked up: 44% under 10 ms, 64% under 100 ms.",
  ]);
});

test("at 390 px the bar form: what the cache decided, where the page comes from, the shared stage", async ({ page }) => {
  await page.setViewportSize({ width: 390, height: 844 });
  await open(page);
  await expect(page.getByTestId("flow-pages")).toHaveAttribute("data-form", "bars");
  await expect(page.getByTestId("html-cache-flow")).toHaveCount(0);
  await expect(page.getByTestId("html-cache-outcome-bar")).toHaveAttribute("aria-label", /^What the HTML cache decided: 69,209 HTML pages answered\. Served from the cache: 26,552 \(38%\); /);
  await expect(page.getByTestId("html-cache-outcome-table").locator("tbody td:first-of-type")).toHaveText(["26,552", "18,558", "22,525", "1,574"]);
  const source = page.getByTestId("html-cache-source-bar");
  await expect(source.locator("[data-part]")).toHaveCount(2);
  await expect(source).toHaveAttribute("aria-label", "Page comes from: 69,209 HTML pages answered. The stored copy: 26,552 (38%); The origin: 42,657 (62%)");
  // The legend form of the first bar: a swatch with the part's class, its name, its meaning.
  const rows = page.getByTestId("html-cache-source-table").locator("tbody tr");
  await expect(rows.locator("th")).toHaveText(["The stored copy of the origin's page; the origin is not asked", "The origin"]);
  await expect(rows.locator("td:first-of-type")).toHaveText(["26,552", "42,657"]);
  await expect(rows.first().locator(".split-swatch")).toHaveClass(/\bpart-1\b/);
  await expect(page.getByTestId("html-cache-stage")).toHaveText(/^Rewritten by the module, then compressed and sent\s*69,209 pages$/);
  // The same order as the flow: decided, comes from, stage, then the timing table.
  const order = await page.getByTestId("html-cache-outcomes").evaluate((s) =>
    ["html-cache-outcome-bar", "html-cache-source-bar", "html-cache-stage", "flow-timing"].map((id) => s.querySelector(`[data-testid="${id}"]`)!.getBoundingClientRect().top),
  );
  expect([...order].sort((a, b) => a - b)).toEqual(order);
  await expect(page.getByTestId("flow-text")).toHaveCount(0);
  expect(await page.evaluate(() => document.documentElement.scrollWidth - document.documentElement.clientWidth)).toBeLessThanOrEqual(0);
});

for (const width of [1280, 1024, 800, 390]) {
  test(`at ${width} px the flow with every label in its column, or the bar form`, async ({ page }) => {
    await page.setViewportSize({ width, height: 900 });
    await open(page);
    await flowOrBars(page, `${width} px`);
  });
}

test("seven-digit counts at the switch width and 1 px above it: the bar form, then the flow with every label clear", async ({ page }) => {
  await page.setViewportSize({ width: 1440, height: 900 });
  await open(page, 100);
  const box = page.getByTestId("flow-pages");
  const min = Number(await box.getAttribute("data-min-width"));
  // The container runs with the window: its width is the window's less a fixed margin.
  const margin = 1440 - (await box.evaluate((el) => el.clientWidth));
  await page.setViewportSize({ width: min + margin - 1, height: 900 });
  await expect(box).toHaveAttribute("data-form", "bars");
  expect(await flowOrBars(page, "1 px under the switch")).toBe("bars");
  await page.setViewportSize({ width: min + margin, height: 900 });
  await expect(box).toHaveAttribute("data-form", "flow");
  expect(await box.evaluate((el) => el.clientWidth)).toBe(min);
  await expect(page.getByTestId("html-cache-flow").locator('.flow-label[data-node="copy"] .flow-line').first()).toHaveText("The stored copy: 2,655,200");
  expect(await flowOrBars(page, "at the switch")).toBe("flow");
  await page.setViewportSize({ width: min + margin + 1, height: 900 });
  await expect(box).toHaveAttribute("data-form", "flow");
  expect(await flowOrBars(page, "1 px above the switch")).toBe("flow");
});

for (const width of [1280, 1024, 800, 390]) {
  test(`seven-digit counts at ${width} px: the flow with every label in its column, or the bar form`, async ({ page }) => {
    await page.setViewportSize({ width, height: 900 });
    await open(page, 100);
    await flowOrBars(page, `${width} px`);
  });
}

test("nine-digit counts at the switch width: the flow with every label clear", async ({ page }) => {
  await page.setViewportSize({ width: 1440, height: 900 });
  await open(page, 10_000);
  const box = page.getByTestId("flow-pages");
  const min = Number(await box.getAttribute("data-min-width"));
  const margin = 1440 - (await box.evaluate((el) => el.clientWidth));
  await page.setViewportSize({ width: min + margin, height: 900 });
  await expect(box).toHaveAttribute("data-form", "flow");
  await expect(page.getByTestId("html-cache-flow").locator('.flow-label[data-node="copy"] .flow-line').nth(1)).toHaveText("265,520,000");
  expect(await flowOrBars(page, "nine digits at the switch")).toBe("flow");
});

/** Two frames: the flow measures its labels in the frame after a layout change, and the page answers. */
async function settled(page: Page) {
  await page.evaluate(() => new Promise<void>((done) => requestAnimationFrame(() => requestAnimationFrame(() => done()))));
  await expect(page.getByTestId("flow-pages")).toHaveAttribute("data-form", /^(flow|bars)$/);
}

const TEXT_SPACING = "* { line-height: 1.5 !important; letter-spacing: 0.12em !important; word-spacing: 0.16em !important; } p { margin-bottom: 2em !important; }";

// Whether every label fits under the reader's text spacing depends on the
// fonts: where one would not, the page shows the bar form instead. Either
// way nothing overlaps.
for (const [scale, at] of [[1, "the switch width"], [10_000, "the switch width"], [100, "1440 px"]] as const) {
  test(`with the reader's text spacing (WCAG 1.4.12) at ${at}, ${String(scale * 26_552).length}-digit counts: the flow with its heads growing their row and every label clear, or the bar form`, async ({ page }) => {
    await page.setViewportSize({ width: 1440, height: 900 });
    await open(page, scale);
    await page.addStyleTag({ content: TEXT_SPACING });
    const box = page.getByTestId("flow-pages");
    if (at === "the switch width") {
      const min = Number(await box.getAttribute("data-min-width"));
      const margin = 1440 - (await box.evaluate((el) => el.clientWidth));
      await page.setViewportSize({ width: min + margin, height: 900 });
      await expect.poll(() => box.evaluate((el) => el.clientWidth)).toBe(min);
    }
    await settled(page);
    const form = await flowOrBars(page, `${at} with text spacing`);
    if (form === "bars") return;
    // A head that wraps makes its row taller: no head reaches into the body under the row.
    const heads = await page.getByTestId("html-cache-flow").evaluate((flow) => {
      const body = flow.querySelector(".flow-body")!.getBoundingClientRect();
      return [...flow.querySelectorAll(".flow-head")].map((h) => ({ text: h.textContent, lines: Math.round(h.getBoundingClientRect().height / parseFloat(getComputedStyle(h).lineHeight)), below: h.getBoundingClientRect().bottom - body.top }));
    });
    for (const h of heads) expect(h.below, `${h.text}`).toBeLessThanOrEqual(0.5);
    // A head wraps at the switch width.
    if (at === "the switch width") expect(Math.max(...heads.map((h) => h.lines))).toBeGreaterThan(1);
  });
}

test("labels that no longer fit their room give way to the bar form, and a wider window tries the flow again", async ({ page }) => {
  await page.setViewportSize({ width: 1440, height: 900 });
  await open(page, 100);
  const box = page.getByTestId("flow-pages");
  await expect(box).toHaveAttribute("data-form", "flow");
  // Spacing far past what any font leaves room for.
  const wide = await page.addStyleTag({ content: ".flow-label { letter-spacing: 0.6em !important; }" });
  await settled(page);
  expect(await flowOrBars(page, "labels too wide")).toBe("bars");
  // Back to normal spacing at the same width: the bar form stays (no flip back and forth).
  await wide.evaluate((el) => el.remove());
  await settled(page);
  expect(await flowOrBars(page, "same width")).toBe("bars");
  // A wider window draws the flow again, its labels measured and clear.
  await page.setViewportSize({ width: 1600, height: 900 });
  await expect(box).toHaveAttribute("data-form", "flow");
  expect(await flowOrBars(page, "wider window")).toBe("flow");
});

test("on a wide screen the flow keeps to its widest and is centred", async ({ page }) => {
  await page.setViewportSize({ width: 2560, height: 1200 });
  await open(page);
  const flow = page.getByTestId("html-cache-flow");
  await expect(flow).toBeVisible();
  const { box, drawn } = await page.getByTestId("flow-pages").evaluate((el) => ({
    box: el.getBoundingClientRect().toJSON() as DOMRect,
    drawn: el.querySelector('[data-testid="html-cache-flow"]')!.getBoundingClientRect().toJSON() as DOMRect,
  }));
  expect(box.width).toBeGreaterThan(1400);
  expect(drawn.width).toBe(1400);
  expect(Math.abs(drawn.left - box.left - (box.right - drawn.right))).toBeLessThanOrEqual(1);
  expect(await flowProblems(page)).toEqual([]);
});

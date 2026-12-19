// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.

// Self-contained: serves the committed bundle and answers every admin
// request from fixtures (see support/mock-admin.ts). Run after build.sh.

import { expect, test, type Page } from "@playwright/test";
import * as F from "./support/fixtures";
import { mockAdmin, openConsole, type Admin, type Leaf, type Responder } from "./support/mock-admin";

// Grouped figures ("3,122") and timestamps must not depend on the machine's locale.
test.use({ locale: "en-US", timezoneId: "UTC" });

function healthy(extra: Partial<Record<Leaf, Responder>> = {}): Partial<Record<Leaf, Responder>> {
  return {
    stats_json: F.STATS_GLOBAL,
    config: F.CONFIG_GLOBAL,
    "v1/daemon/health": F.HEALTH_OK,
    "v1/daemon/stats": F.DAEMON_STATS,
    message_history: F.messageGroups([]),
    ...extra,
  };
}

async function open(page: Page, admin: Admin, replies: Partial<Record<Leaf, Responder>>) {
  const mock = await mockAdmin(page, admin, replies);
  const errors: string[] = [];
  page.on("pageerror", (e) => errors.push(e.message));
  await openConsole(page, admin);
  await expect(page.getByTestId("module-card")).toBeVisible();
  return { mock, errors };
}

async function expectNoJunk(page: Page) {
  const text = await page.locator("main").innerText();
  expect(text).not.toMatch(/NaN|undefined|null|\[object Object\]/);
}

test.describe("Overview", () => {
  test("is the landing page and the first navigation item", async ({ page }) => {
    const { errors } = await open(page, "pagespeed_admin", healthy({ config: F.CONFIG_VHOST, stats_json: F.STATS_VHOST }));
    await expect(page.getByRole("heading", { level: 1, name: "Overview" })).toBeVisible();
    await expect(page.locator(".nav-item").first()).toHaveText("Overview");
    await expect(page.locator(".nav-item").nth(1)).toHaveText("Savings");
    await expect(page.locator(".nav-item").nth(2)).toHaveText("Graphs");
    await expect(page.locator(".nav-item").nth(3)).toHaveText("Cache");
    await expect(page.locator(".nav-item").nth(4)).toHaveText("Logs");
    await expect(page.locator(".nav-item").nth(5)).toHaveText("Statistics");
    expect(errors).toEqual([]);
  });

  test("global admin: whole-server scope, module and optimizer figures", async ({ page }) => {
    await open(page, "pagespeed_global_admin", healthy());
    await expect(page.getByTestId("overview-scope")).toHaveText("Whole server (all hosts)");
    await expect(page.getByTestId("module-bytes-saved")).toContainText("12.3 MB");
    await expect(page.getByTestId("module-bytes-saved")).toContainText("47% of 26.4 MB");
    await expect(page.getByTestId("served-base")).toHaveText("3,122 of 12,006 requests by their original URL");
    await expect(page.getByTestId("optimizer-state")).toHaveText("Running");
    await expect(page.getByTestId("optimizer-card")).toContainText("2.0.41");
    await expect(page.getByTestId("optimizer-savings")).toContainText("673 KB");
    await expectNoJunk(page);
  });

  test("per-vhost admin: names the host and shows its own figures", async ({ page }) => {
    await open(page, "pagespeed_admin", healthy({ config: F.CONFIG_VHOST, stats_json: F.STATS_VHOST }));
    await expect(page.getByTestId("overview-scope")).toContainText("This host (www.example.test:80)");
    // Per-host statistics are on: the line names the host and adds nothing.
    await expect(page.getByTestId("overview-scope")).toHaveText("This host (www.example.test:80)");
    await expect(page.getByTestId("module-bytes-saved")).toContainText("281 KB");
    await expect(page.getByTestId("tile-served").getByTestId("served-share")).toContainText("of requests of every type");
    await expect(page.getByTestId("served-base")).toHaveText("7 of 1,651 requests by their original URL");
    await expect(page.getByTestId("optimizer-state")).toHaveText("Running");
    await expectNoJunk(page);
  });

  test("an older module build: no share without its counters", async ({ page }) => {
    await open(page, "pagespeed_admin", healthy({ config: F.CONFIG_VHOST, stats_json: F.STATS_OLD_BUILD }));
    await expect(page.getByTestId("tile-served")).toHaveCount(0);
    await expect(page.getByTestId("module-bytes-saved")).toContainText("281 KB");
    await expectNoJunk(page);
  });

  test("agent traffic: HTML pages by client, with shares", async ({ page }) => {
    await open(page, "pagespeed_global_admin", healthy({ stats_json: F.STATS_AGENT_TRAFFIC }));
    const card = page.getByTestId("agent-traffic-card");
    await expect(card).toBeVisible();
    await expect(card).toContainText("120 HTML pages");
    await expect(page.getByTestId("agent-traffic-known")).toContainText("30");
    await expect(page.getByTestId("agent-traffic-known")).toContainText("25%");
    await expect(page.getByTestId("agent-traffic-other")).toContainText("75%");
    await expect(page.getByTestId("agent-traffic-note")).toContainText("AgentClassCounters off");
    await expect(card.getByRole("heading", { name: /^AI agent traffic/ })).toBeVisible();
    await expect(page.getByTestId("agent-traffic-other")).toContainText("Other visitors");
    // No lookups counted in this fixture: no hit-rate line.
    await expect(page.getByTestId("agent-traffic-lookup")).toHaveCount(0);
    await expectNoJunk(page);
  });

  test("agent traffic: the HTML cache hit rate for agents, and what the whole-server console read about signatures", async ({ page }) => {
    const stats = F.ok({
      ...(F.STATS_AGENT_TRAFFIC.body as object),
      variables: {
        ...((F.STATS_AGENT_TRAFFIC.body as { variables: Record<string, number> }).variables),
        daemon_html_lookup_served_agent: 8042,
        daemon_html_lookup_miss_agent: 6067,
      },
    });
    await open(page, "pagespeed_global_admin", healthy({ stats_json: stats }));
    await expect(page.getByTestId("agent-traffic-lookup")).toHaveText(
      "HTML cache hit rate for AI agents (signed or known by User-Agent): 57% of 14,109 pages looked up",
    );
    // WebBotAuth is set per server block: the server-wide configuration does not say a site checks none.
    await expect(page.getByTestId("agent-traffic-unsigned")).toHaveText(
      "No signed page has been counted yet. Signatures are checked only where WebBotAuth is on.",
    );
    await expectNoJunk(page);
  });

  test("agent traffic: a per-host console whose configuration checks no signatures says no agent counts as signed", async ({ page }) => {
    await open(page, "pagespeed_admin", healthy({ config: F.CONFIG_VHOST, stats_json: F.STATS_AGENT_TRAFFIC }));
    await expect(page.getByTestId("agent-traffic-unsigned")).toHaveText(
      "Signatures are not checked on this server, so no agent counts as signed.",
    );
  });

  test("agent traffic: no card before the first counted page", async ({ page }) => {
    await open(page, "pagespeed_global_admin", healthy());
    await expect(page.getByTestId("agent-traffic-card")).toHaveCount(0);
  });

  test("scope falls back to the admin path when the configuration cannot be read", async ({ page }) => {
    await open(page, "pagespeed_global_admin", healthy({ config: { status: 500, body: { error: "x" } } }));
    await expect(page.getByTestId("overview-scope")).toHaveText("Whole server (all hosts)");
  });

  test("daemon absent (unreachable): the module card keeps working", async ({ page }) => {
    const { errors } = await open(page, "pagespeed_admin", healthy({ "v1/daemon/health": F.UNREACHABLE, "v1/daemon/stats": F.UNREACHABLE }));
    await expect(page.getByTestId("module-bytes-saved")).toContainText("12.3 MB");
    await expect(page.getByTestId("optimizer-state")).toHaveText("Not answering");
    await expect(page.getByTestId("optimizer-card")).toContainText("configured but not answering");
    await expect(page.getByTestId("optimizer-empty")).toContainText("Retrying on every refresh.");
    await expectNoJunk(page);
    expect(errors).toEqual([]);
  });

  test("daemon absent (not configured): an ordinary module-only server", async ({ page }) => {
    await open(page, "pagespeed_admin", healthy({
      stats_json: F.STATS_MODULE_ONLY,
      "v1/daemon/health": F.NOT_CONFIGURED,
      "v1/daemon/stats": F.NOT_CONFIGURED,
    }));
    await expect(page.getByTestId("optimizer-state")).toHaveText("Not configured");
    await expect(page.getByTestId("module-bytes-saved")).toContainText("12.3 MB");
    await expect(page.getByTestId("module-served")).toHaveCount(0);
  });

  test("a non-string health version does not render junk", async ({ page }) => {
    await open(page, "pagespeed_admin", healthy({ "v1/daemon/health": F.HEALTH_BAD_VERSION }));
    await expect(page.getByTestId("optimizer-card")).not.toContainText("[object Object]");
    await expectNoJunk(page);
  });

  test("empty statistics: onboarding card, no figures", async ({ page }) => {
    await open(page, "pagespeed_admin", healthy({ stats_json: F.STATS_EMPTY, "v1/daemon/stats": F.DAEMON_STATS_EMPTY }));
    await expect(page.getByTestId("overview-empty")).toContainText("The module is running. Nothing has been optimized yet.");
    await expect(page.getByTestId("module-bytes-saved")).toHaveCount(0);
    await expect(page.getByTestId("optimizer-savings")).toHaveCount(0);
    await expectNoJunk(page);
  });

  test("optimizer below the floor (endpoint not provided): module card intact", async ({ page }) => {
    await open(page, "pagespeed_admin", healthy({ "v1/daemon/stats": F.UNSUPPORTED }));
    await expect(page.getByTestId("module-bytes-saved")).toContainText("12.3 MB");
    await expect(page.getByTestId("optimizer-state")).toHaveText("Running");
    await expect(page.getByTestId("optimizer-outdated")).toBeVisible();
    await expect(page.getByTestId("optimizer-below-floor")).toHaveCount(0);
    await expect(page.getByTestId("optimizer-savings")).toHaveCount(0);
  });

  test("optimizer below the floor (version older than the minimum): module card intact", async ({ page }) => {
    await open(page, "pagespeed_admin", healthy({ "v1/daemon/health": F.HEALTH_BELOW_FLOOR }));
    await expect(page.getByTestId("module-bytes-saved")).toContainText("12.3 MB");
    await expect(page.getByTestId("optimizer-state")).toHaveText("Running");
    await expect(page.getByTestId("optimizer-card")).toContainText("2.0.3");
    await expect(page.getByTestId("optimizer-below-floor")).toContainText("2.0.41");
    await expect(page.getByTestId("optimizer-outdated")).toHaveCount(0);
  });

  test("a busy statistics read keeps the optimizer figures", async ({ page }) => {
    // Deterministic by construction: the flag is armed right before the
    // action that triggers the next poll, and the mock answers 429 to the
    // next stats request while it is armed -- not tied to a call index,
    // which a slow run could shift past the click.
    let busy = false;
    await open(page, "pagespeed_admin", healthy({
      "v1/daemon/stats": () => {
        if (busy) {
          busy = false;
          return F.BUSY;
        }
        return F.DAEMON_STATS;
      },
    }));
    await expect(page.getByTestId("optimizer-savings")).toContainText("673 KB");
    busy = true;
    await Promise.all([
      page.waitForResponse((r) => r.url().endsWith("/v1/daemon/stats") && r.status() === 429),
      page.getByRole("button", { name: "Refresh", exact: true }).click(),
    ]);
    await page.waitForTimeout(300);
    await expect(page.getByTestId("optimizer-savings")).toContainText("673 KB");
    await expect(page.getByTestId("optimizer-state")).toHaveText("Running");
  });

  test("all worker threads busy is a note, not a start-up state", async ({ page }) => {
    await open(page, "pagespeed_admin", healthy({ "v1/daemon/health": F.HEALTH_BUSY }));
    await expect(page.getByTestId("optimizer-state")).toHaveText("Running");
    await expect(page.getByTestId("optimizer-busy")).toHaveText("All optimizer threads busy.");
  });

  test("module statistics unavailable: an error, and the optimizer card still renders", async ({ page }) => {
    await mockAdmin(page, "pagespeed_admin", healthy({ stats_json: F.MODULE_FAILURE }));
    await openConsole(page, "pagespeed_admin");
    await expect(page.getByTestId("module-error")).toContainText("Could not load the module statistics.");
    await expect(page.getByTestId("optimizer-state")).toHaveText("Running");
  });

  test("links lead to the detail pages", async ({ page }) => {
    await open(page, "pagespeed_admin", healthy());
    // A figure is plain text; its drill-down is a link of its own in the tile.
    await expect(page.getByTestId("module-fetch-failures").getByRole("link")).toHaveCount(0);
    await expect(page.getByTestId("module-bytes-saved").getByRole("link")).toHaveCount(0);
    await page.getByTestId("module-fetch-failures-link").click();
    await expect(page).toHaveURL(/#\/logs\?source=module&level=warning$/);
  });

  test("one sample per refresh interval: no request storm", async ({ page }) => {
    const { mock } = await open(page, "pagespeed_admin", healthy());
    await page.waitForTimeout(1500);
    expect(mock.calls("stats_json")).toBeLessThanOrEqual(2);
    await page.waitForTimeout(11_000);
    const n = mock.calls("stats_json");
    expect(n).toBeGreaterThanOrEqual(2);
    expect(n).toBeLessThanOrEqual(5);
    // One sample = one read of each source (allow one sample in flight).
    expect(Math.abs(mock.calls("v1/daemon/health") - n)).toBeLessThanOrEqual(1);
    expect(Math.abs(mock.calls("v1/daemon/stats") - n)).toBeLessThanOrEqual(1);
    expect(mock.calls("config")).toBe(1);
  });
});

// The page answers first: one sentence with the state and the figures behind
// it, then the tiles. Each number carries the scope and the time base of its
// own source; the two savings figures are never added up.
test.describe("Overview verdict and tiles", () => {
  const HOUR = 3_600_000;
  const vars = (reply: typeof F.STATS_GLOBAL) => (reply.body as { variables: Record<string, number> }).variables;
  const withBody = (reply: typeof F.STATS_GLOBAL, patch: Record<string, unknown>) => ({
    ...reply,
    body: { ...(reply.body as Record<string, unknown>), ...patch },
  });
  /** Statistics whose web server started `ageMs` ago. */
  const statsStarted = (reply: typeof F.STATS_GLOBAL, ageMs: number): Responder => () =>
    withBody(reply, { variables: { ...vars(reply), process_start_ms: Date.now() - ageMs } });
  /** Optimizer statistics whose optimizer started `ageMs` ago. */
  const optimizerStarted = (ageMs: number): Responder => () => withBody(F.DAEMON_STATS, { started_at_ms: Date.now() - ageMs });
  const steady = (extra: Partial<Record<Leaf, Responder>> = {}) =>
    healthy({ stats_json: statsStarted(F.STATS_GLOBAL, 26 * HOUR), "v1/daemon/stats": optimizerStarted(3 * HOUR), ...extra });

  /** The element starts inside the first viewport: nothing to scroll for. */
  async function inFirstViewport(page: Page, testId: string): Promise<boolean> {
    const box = await page.getByTestId(testId).first().boundingBox();
    const viewport = page.viewportSize();
    return box !== null && viewport !== null && box.y >= 0 && box.y + Math.min(box.height, 40) <= viewport.height;
  }

  test("whole server: the optimizer's serves and savings since it started, and that figure leads", async ({ page }) => {
    await open(page, "pagespeed_global_admin", steady());
    await expect(page.getByTestId("health-summary")).toHaveText(
      "Working. The optimizer counted 242 optimized responses served from its cache, 673 KB saved since the optimizer started 3 h ago. Nothing needs action.",
    );
    await expect(page.getByTestId("health-strip")).toHaveClass(/health-strip-ok/);
    await expect(page.getByTestId("health-dot")).toHaveClass(/status-dot-ok/);
    // One leading figure: the optimizer's transfer savings, in the second tile.
    const lead = page.getByTestId("overview-lead-figure");
    await expect(lead).toHaveCount(1);
    await expect(lead).toHaveText("673 KB");
    await expect(page.getByTestId("tile-cache").getByTestId("overview-lead-figure")).toHaveCount(1);
    await expect(page.getByTestId("tile-cache").getByTestId("optimizer-savings")).toContainText("saved, 3% of 21.4 MB");
    // One line of context in the tile; how the figure is measured sits with the by-type table.
    await expect(page.getByTestId("tile-cache").getByTestId("optimizer-savings").locator("p")).toHaveCount(2);
    await expect(page.getByTestId("tile-cache").getByTestId("savings-qualifier")).toHaveCount(0);
    // The optimizer card states the optimizer's state; its own figures are on Savings.
    await expect(page.getByTestId("optimizer-card").getByTestId("savings-qualifier")).toHaveCount(0);
    // The two figures are kept apart in words, never added up.
    await expect(page.getByTestId("savings-relation")).toHaveText("Not included in Rewrite-time savings.");
    await expect(page.getByTestId("tile-rewriting").getByTestId("module-bytes-saved")).toContainText("12.3 MB");
    const main = await page.locator("main").innerText();
    expect(main).not.toContain("12.9 MB"); // 12.3 MB + 673 KB
    // Each tile names its own time base.
    await expect(page.getByTestId("tile-rewriting").getByTestId("since-module")).toHaveText("since the web server started 1 d ago");
    await expect(page.getByTestId("tile-cache").getByTestId("since-optimizer")).toHaveText("since the optimizer started 3 h ago");
    // Once per source: the other module tile does not repeat it.
    await expect(page.getByTestId("since-module")).toHaveCount(1);
    await expect(page.getByTestId("tile-fetch-failures").locator(".stat-tile-context")).toHaveCount(0);
    // Below the tiles: one table by type, and no second one.
    await expect(page.getByTestId("module-by-type").locator("tbody tr")).toHaveCount(3);
    await expect(page.getByTestId("optimizer-by-type")).toHaveCount(0);
    await expect(page.locator("main table")).toHaveCount(1);
    await expectNoJunk(page);
  });

  test("a figure is plain text in the text colour; a zero is not a link and not an alert", async ({ page }) => {
    await open(page, "pagespeed_global_admin", steady());
    const failures = page.getByTestId("module-fetch-failures");
    await expect(failures).toHaveText("0");
    const text = await page.locator("h1").evaluate((el) => getComputedStyle(el).color);
    for (const id of ["module-fetch-failures", "overview-lead-figure"]) {
      const figure = page.getByTestId(id);
      expect(await figure.evaluate((el) => getComputedStyle(el).color), id).toBe(text);
      expect(await figure.evaluate((el) => getComputedStyle(el).textDecorationLine), id).toBe("none");
      expect(await figure.evaluate((el) => el.closest("a") === null && el.querySelector("a") === null), id).toBe(true);
    }
    // The drill-down is its own link, at least 24 px tall.
    for (const link of await page.getByTestId("overview-tiles").locator("a.stat-tile-link").all()) {
      expect((await link.boundingBox())!.height).toBeGreaterThanOrEqual(24);
    }
    await expect(page.getByTestId("overview-tiles").locator("a.stat-tile-link")).toHaveCount(4);
  });

  test("per host: this site's rewriting leads; the optimizer is named by state, its figures stay whole-server", async ({ page }) => {
    await open(page, "pagespeed_admin", steady({ config: F.CONFIG_VHOST, stats_json: statsStarted(F.STATS_VHOST, 26 * HOUR) }));
    const verdict = page.getByTestId("health-summary");
    await expect(verdict).toHaveText("Working. 281 KB saved by rewriting since the web server started 1 d ago. Nothing needs action.");
    // The optimizer's whole-server figures are not in the sentence and not in a tile.
    await expect(verdict).not.toContainText("673 KB");
    await expect(verdict).not.toContainText("242");
    await expect(page.getByTestId("tile-rewriting").getByTestId("overview-lead-figure")).toHaveText("281 KB");
    await expect(page.getByTestId("overview-tiles").getByTestId("optimizer-savings")).toHaveCount(0);
    // The muted whole-server card states the optimizer's state only, labelled as the whole server's.
    const card = page.getByTestId("optimizer-card");
    await expect(card).toHaveClass(/card-muted/);
    await expect(card.getByTestId("optimizer-savings")).toHaveCount(0);
    await expect(card.getByTestId("optimizer-scope-note")).toContainText("The optimizer serves all hosts, so its state is the whole server's.");
    // This site's own count of serves from the optimizer's cache is a tile, with its base and how to read a low share.
    await expect(page.getByTestId("tile-served").getByTestId("served-share")).toContainText("of requests of every type");
    await expect(page.getByTestId("tile-served").getByTestId("served-base")).toHaveText(/^[\d,]+ of 1,651 requests by their original URL$/);
    await expect(page.getByTestId("serve-share-judgement")).toHaveText(
      "Normal when most requests are pages: the optimizer's cache answers CSS, JavaScript and images.",
    );
    await expect(page.getByTestId("optimizer-card").locator(".scope-chip")).toHaveText("whole server");
  });

  test("module only, delivered sizes counted: the sentence and the first tile state what was saved in delivery", async ({ page }) => {
    const noCacheServes = Object.fromEntries(Object.keys(F.DELIVERED_ZERO).filter((name) => name.startsWith("ipro_")).map((name) => [name, 0]));
    await open(page, "pagespeed_admin", healthy({
      stats_json: F.statsDelivered(26 * HOUR, { ipro_daemon_served: 0, ipro_daemon_fallthrough: 0, ...noCacheServes }),
      "v1/daemon/health": F.NOT_CONFIGURED,
      "v1/daemon/stats": F.NOT_CONFIGURED,
    }));
    await expect(page.getByTestId("health-summary")).toHaveText(
      "Working. The module sent optimized responses 68% smaller (38.5 MB saved) since the web server started 1 d ago. Nothing needs action.",
    );
    const tile = page.getByTestId("tile-rewriting");
    await expect(tile.getByRole("heading")).toHaveText("Saved by the module");
    // The share leads; the bytes, of what, follow.
    await expect(page.getByTestId("overview-lead-figure")).toHaveText("68% smaller");
    await expect(tile).toContainText("38.5 MB of 57.0 MB since the web server started 1 d ago");
    // No optimizer and nothing from its cache: no second savings tile.
    await expect(page.getByTestId("tile-cache")).toHaveCount(0);
    // The table by type is the same figure, on the same time base.
    await expect(page.getByTestId("module-by-type")).toContainText("Saved by the module, by type, since the web server started 1 d ago");
  });

  test("one saved answer: two figures on one time base, each led by its share, never added up", async ({ page }) => {
    await open(page, "pagespeed_global_admin", steady({ stats_json: F.statsDelivered(26 * HOUR) }));
    const verdict = page.getByTestId("health-summary");
    await expect(verdict).toHaveText(
      "Working. The module sent optimized responses 68% smaller (38.5 MB saved) and the optimizer's cache saved 4.08 MB, " +
        "since the web server started 1 d ago. Nothing needs action.",
    );
    // The figure sentence: 25 words or fewer, a percentage or bytes, and a time base.
    const text = (await verdict.innerText()).replace(/\s+/g, " ").trim();
    const sentence = text.slice("Working. ".length, text.indexOf(" Nothing needs action."));
    expect(sentence.split(" ").length).toBeLessThanOrEqual(25);
    expect(sentence).toMatch(/\d+%|\d+(\.\d+)? (B|KB|MB|GB)/);
    expect(sentence).toContain("since the web server started");
    // The two tiles: the same form and the same time base.
    const module = page.getByTestId("tile-rewriting");
    const cache = page.getByTestId("tile-cache");
    await expect(module.getByRole("heading")).toHaveText("Saved by the module");
    await expect(cache.getByRole("heading")).toHaveText("Saved by the optimizer's cache");
    await expect(page.getByTestId("overview-lead-figure")).toHaveText("68% smaller");
    await expect(cache.getByTestId("tile-cache-value")).toHaveText("64% smaller");
    await expect(module).toContainText("38.5 MB of 57.0 MB since the web server started 1 d ago");
    await expect(cache).toContainText("4.08 MB of 6.39 MB since the web server started 1 d ago");
    // The rule that keeps them apart stands once, under the second tile.
    await expect(cache.getByTestId("savings-relation")).toHaveText("Not included in Saved by the module.");
    await expect(page.getByTestId("savings-relation")).toHaveCount(1);
    expect(await page.locator("main").innerText()).not.toContain("42.5 MB"); // 38.5 MB + 4.08 MB
    // Each share carries its base, its window and its read.
    const share = page.getByTestId("overview-lead-figure");
    await expect(share).toHaveAttribute("data-base", "bytes of the originals");
    await expect(module).toHaveAttribute("data-window", "since the web server started 1 d ago");
    await expect(module).toHaveAttribute("data-source", "module");
    // The served share prints its base: optimized copies, by their original URL.
    await expect(page.getByTestId("tile-served").getByTestId("served-base")).toHaveText(/^[\d,]+ of [\d,]+ requests by their original URL$/);
    // Above the fold: two saved totals, both since the web server started.
    await page.setViewportSize({ width: 1440, height: 900 });
    const saved = page.getByTestId("overview-tiles").locator(".stat-tile").filter({ has: page.getByRole("heading", { name: /^Saved by/ }) });
    await expect(saved).toHaveCount(2);
    for (const tile of await saved.all()) {
      await expect(tile).toContainText("since the web server started 1 d ago");
      const box = (await tile.boundingBox())!;
      expect(box.y + box.height).toBeLessThanOrEqual(900);
    }
  });

  test("too early: the served tile counts requests so far, and the line ends there", async ({ page }) => {
    await open(page, "pagespeed_global_admin", steady({ stats_json: F.statsDelivered(5 * 60_000) }));
    await expect(page.getByTestId("health-summary")).toContainText("Percentages show after 15 min.");
    const share = page.getByTestId("tile-served").getByTestId("served-share");
    await expect(share).toHaveText(/^of [\d,]+ requests of every type so far\s*$/);
    await expect(page.getByTestId("tile-served").getByTestId("served-base")).toHaveCount(0);
    // The table's percentage cells say "so far" while the clock is young.
    const soFar = page.getByTestId("module-by-type").locator(".so-far");
    await expect(soFar.first()).toBeVisible();
    for (const cell of await soFar.all()) await expect(cell).toHaveText(/^(\S+ so far|—)$/);
  });

  test("in reading order: verdict, tiles, findings, one table by type, then Inspect a URL", async ({ page }) => {
    await open(page, "pagespeed_global_admin", steady({ stats_json: F.statsDelivered(26 * HOUR) }));
    const ids = ["health-strip", "overview-tiles", "findings-anchor", "module-card", "inspect-url-form"];
    await expect(page.getByTestId("health-summary")).toContainText("Working.");
    await expect(page.getByTestId("module-by-type")).toBeVisible();
    // One read of the layout, so nothing moves between two measurements.
    const tops = await page.evaluate(
      (ids) => ids.map((id) => document.querySelector(`[data-testid="${id}"]`)!.getBoundingClientRect().top),
      ids,
    );
    // An empty findings list takes no height, so its neighbour may start where it does.
    for (let i = 1; i < tops.length; i++) expect(tops[i], ids[i]).toBeGreaterThanOrEqual(tops[i - 1]);
    expect(tops[4]).toBeGreaterThan(tops[3]);
    // The one table is what visitors received, by type, on the first tile's time base.
    const table = page.getByTestId("module-by-type");
    await expect(page.locator("main table")).toHaveCount(1);
    await expect(table.locator("caption")).toHaveText("Saved by the module, by type, since the web server started 1 d ago");
    await expect(table.locator("thead th")).toHaveText(["Type", "Original", "Sent", "Saved", "Smaller by"], { useInnerText: true });
    await expect(table.locator("tbody")).toContainText("75%");
    // The findings count sits at the strip's right edge, on one line. The sentence beside it keeps
    // the reading measure: at 1440 px this one takes two lines.
    await page.setViewportSize({ width: 1440, height: 900 });
    const findings = page.locator(".verdict-findings");
    expect(await findings.evaluate((el) => getComputedStyle(el).whiteSpace)).toBe("nowrap");
    const edge = await page.getByTestId("health-strip").evaluate((el) => {
      const box = el.getBoundingClientRect();
      const style = getComputedStyle(el);
      return box.right - parseFloat(style.borderRightWidth) - parseFloat(style.paddingRight);
    });
    const count = (await findings.boundingBox())!;
    expect(Math.abs(count.x + count.width - edge)).toBeLessThanOrEqual(1);
    const lines = await page.locator(".verdict-text").evaluate(
      (el) => el.getBoundingClientRect().height / parseFloat(getComputedStyle(el).lineHeight),
    );
    expect(lines).toBeLessThan(2.5);
  });

  test("on a phone the table by type stays a grid with a short share header, and nothing scrolls sideways", async ({ page }) => {
    await page.setViewportSize({ width: 320, height: 800 });
    await open(page, "pagespeed_global_admin", steady({ stats_json: F.statsDelivered(26 * HOUR) }));
    const table = page.getByTestId("module-by-type");
    await expect(table).toBeVisible();
    // A grid: the header row is on screen and each row is a table row, not a card.
    await expect(table.locator("thead")).not.toHaveCSS("position", "absolute");
    expect(await table.locator("tbody tr").first().evaluate((el) => getComputedStyle(el).display)).toBe("table-row");
    await expect(table.locator("thead th").first()).toHaveText("Type");
    // The share column shows a short header; the column keeps its full name.
    const share = table.locator("thead th").last();
    await expect(share.locator(".col-short")).toBeVisible();
    await expect(share.locator(".col-short")).toHaveText("%");
    expect((await share.locator(".col-long").boundingBox())!.width).toBeLessThanOrEqual(1);
    await expect(table.getByRole("columnheader", { name: "Smaller by", exact: true })).toHaveCount(1);
    expect(await table.evaluate((el) => getComputedStyle(el).fontSize)).toBe("12px");
    expect(
      await page.evaluate(() => document.scrollingElement!.scrollWidth <= document.scrollingElement!.clientWidth + 1),
    ).toBe(true);
  });

  test("one reason holding savings back, under the findings, with a link to its fix", async ({ page }) => {
    await open(page, "pagespeed_global_admin", steady({ stats_json: F.statsDelivered(26 * HOUR, { resource_url_domain_rejections: 36, num_resource_fetch_failures: 3 }) }));
    const line = page.getByTestId("overview-next-step");
    await expect(line).toHaveText("36 resources skipped: their host is not authorized. How to fix");
    await expect(page.getByTestId("holding-back-link")).toHaveAttribute("href", "#/savings?section=holding-back&reason=domain");
    // The unusable-resources tile leads to the row that counts failed fetches.
    await expect(page.getByTestId("module-fetch-failures-why")).toHaveAttribute("href", "#/savings?section=holding-back&reason=not-safe");
    await page.getByTestId("holding-back-link").click();
    await expect(page.getByTestId("reason-domain")).toBeInViewport();
  });

  test("just restarted with a warm cache: the first tile says nothing was sent yet, not a zero saving", async ({ page }) => {
    await open(page, "pagespeed_admin", healthy({
      stats_json: F.STATS_JUST_RESTARTED,
      "v1/daemon/health": F.NOT_CONFIGURED,
      "v1/daemon/stats": F.NOT_CONFIGURED,
    }));
    const tile = page.getByTestId("tile-rewriting");
    await expect(tile.getByRole("heading")).toHaveText("Saved by the module");
    await expect(tile.locator(".stat-tile-value")).toHaveText("—");
    await expect(tile).toContainText("no optimized response sent yet");
    await expect(tile).not.toContainText("%");
    await expect(tile).not.toContainText("0 B");
    await expect(page.getByTestId("health-summary")).toContainText("Running. The web server started 2 min ago. Percentages show after 15 min.");
  });

  test("module only: the rewriting figure leads, there is no optimizer-cache tile, and the optimizer can be added", async ({ page }) => {
    await open(page, "pagespeed_admin", healthy({
      stats_json: statsStarted(F.STATS_MODULE_ONLY, 26 * HOUR),
      "v1/daemon/health": F.NOT_CONFIGURED,
      "v1/daemon/stats": F.NOT_CONFIGURED,
    }));
    await expect(page.getByTestId("health-summary")).toHaveText(
      "Working. 12.3 MB saved by rewriting since the web server started 1 d ago. Nothing needs action.",
    );
    await expect(page.getByTestId("overview-lead-figure")).toHaveText("12.3 MB");
    await expect(page.getByTestId("tile-cache")).toHaveCount(0);
    await expect(page.getByTestId("overview-tiles").locator(".stat-tile")).toHaveCount(2);
    await expect(page.getByTestId("optimizer-card").getByTestId("optimizer-state")).toHaveText("Not configured");
    const add = page.getByTestId("add-optimizer");
    await expect(add).toHaveText("Set up the optimizer");
    await expect(add).toHaveAttribute("href", "https://modpagespeed.com/docs/configuration/#area-optimizer-worker");
    await expect(add).toHaveAttribute("rel", "noopener noreferrer");
  });

  test("per-host console without an optimizer: no note about the optimizer's whole-server figures", async ({ page }) => {
    await open(page, "pagespeed_admin", healthy({
      config: F.CONFIG_VHOST,
      stats_json: F.STATS_VHOST,
      "v1/daemon/health": F.NOT_CONFIGURED,
      "v1/daemon/stats": F.NOT_CONFIGURED,
    }));
    await expect(page.getByTestId("optimizer-card")).toContainText("No optimizer is configured for this server");
    await expect(page.getByTestId("optimizer-scope-note")).toHaveCount(0);
  });

  test("warm-up applies per source: a restarted optimizer does not hide the module's figure", async ({ page }) => {
    await open(page, "pagespeed_global_admin", steady({ "v1/daemon/stats": optimizerStarted(4 * 60_000) }));
    // The optimizer's own figure waits for its warm-up: the module's figure leads the sentence.
    await expect(page.getByTestId("health-summary")).toHaveText(
      "Working. 12.3 MB saved by rewriting since the web server started 1 d ago. Nothing needs action · 1 note.",
    );
    // No share is printed for the warming source, and no bare dash stands in for it.
    const savings = page.getByTestId("optimizer-savings");
    await expect(savings).toContainText("saved of 21.4 MB so far, since the optimizer started 4 min ago");
    await expect(savings).not.toContainText("%");
    await expect(savings).not.toContainText("—");
    await expect(page.getByTestId("tile-cache").getByTestId("warming-pill")).toHaveCount(1);
    await expect(page.getByTestId("overview-tiles").getByTestId("warming-pill")).toHaveCount(1);
    await expect(page.getByTestId("tile-rewriting").getByTestId("warming-pill")).toHaveCount(0);
    await expect(page.getByTestId("module-bytes-saved")).toContainText("47% of 26.4 MB");
  });

  test("every source early: no figure in the sentence", async ({ page }) => {
    await open(page, "pagespeed_global_admin", steady({
      stats_json: statsStarted(F.STATS_GLOBAL, 9 * 60_000),
      "v1/daemon/stats": optimizerStarted(4 * 60_000),
    }));
    const verdict = page.getByTestId("health-summary");
    await expect(verdict).toContainText("Running. The web server started 9 min ago. Percentages show after 15 min.");
    await expect(verdict).not.toContainText(/KB|MB/);
    await expect(page.getByTestId("health-strip")).toHaveClass(/health-strip-info/);
  });

  test("first run: running with no traffic, and three next steps instead of empty figures", async ({ page }) => {
    await open(page, "pagespeed_admin", healthy({
      stats_json: statsStarted(F.STATS_EMPTY, 2 * HOUR),
      "v1/daemon/health": F.NOT_CONFIGURED,
      "v1/daemon/stats": F.NOT_CONFIGURED,
    }));
    await expect(page.getByTestId("health-summary")).toHaveText(
      "Running. No traffic seen yet. Nothing needs action.",
    );
    await expect(page.getByTestId("health-strip")).toHaveClass(/health-strip-info/);
    await expect(page.getByTestId("overview-tiles")).toHaveCount(0);
    await expect(page.getByTestId("overview-lead-figure")).toHaveCount(0);
    const steps = page.getByTestId("overview-next-steps").locator("li");
    await expect(steps).toHaveCount(3);
    await expect(steps.nth(0)).toContainText("Load a page of this site");
    // The check names this site's own address, with Copy.
    const origin = await page.evaluate(() => location.origin);
    await expect(page.getByTestId("overview-header-check")).toHaveText(
      `curl -sI '${origin}/' | grep -i -E 'x-mod-pagespeed|x-page-speed'`,
    );
    await expect(page.getByTestId("overview-header-copy")).toBeVisible();
    await expect(steps.nth(2)).toHaveText("Return to this page. Figures appear with the first optimized response.");
    // Above the steps, a checklist from what the page already read.
    const setup = page.getByTestId("overview-setup");
    await expect(setup.locator("li")).toHaveCount(5);
    await expect(page.getByTestId("setup-module")).toHaveAttribute("data-state", "done");
    await expect(page.getByTestId("setup-traffic")).toHaveAttribute("data-state", "todo");
    await expect(page.getByTestId("setup-optimizer")).toContainText("Optimizer: not configured (optional)");
    await expect(page.getByTestId("setup-optimizer")).toHaveAttribute("data-state", "optional");
    // No admin request in the log proves nothing: never a tick.
    await expect(page.getByTestId("setup-admin")).toHaveAttribute("data-state", "unknown");
    // Inspect a URL waits for traffic.
    await expect(page.getByTestId("inspect-url-form")).toHaveCount(0);
    await expect(page.getByTestId("optimizer-card").getByTestId("optimizer-state")).toHaveText("Not configured");
    await expect(page.getByTestId("add-optimizer")).toBeVisible();
    await expectNoJunk(page);
  });

  test("one signal: an error says Needs attention in red; findings are marked in words where they are counted", async ({ page }) => {
    await open(page, "pagespeed_global_admin", steady({ "v1/daemon/health": F.HEALTH_CHECK_FAILING }));
    await expect(page.getByTestId("health-summary")).toContainText(
      /^Needs attention\. Optimizer health check failing\. .* Error 1 finding needs action\.$/,
    );
    // The dot and the rule follow the word: an error is red.
    await expect(page.getByTestId("health-strip")).toHaveClass(/health-strip-error/);
    await expect(page.getByTestId("health-dot")).toHaveClass(/status-dot-error/);
    await expect(page.getByTestId("health-dot")).not.toHaveClass(/status-dot-ok/);
    // The findings' level is a word beside the count, not a colour alone.
    const mark = page.getByTestId("findings-mark");
    await expect(mark).toHaveText("Error");
    await expect(mark).toHaveClass(/level-badge-error/);
    await expect(page.getByTestId("findings-summary")).toHaveText("1 finding needs action");
    // The count is a link to the findings: it scrolls there and takes focus, and the page stays.
    await page.setViewportSize({ width: 390, height: 844 });
    const link = page.getByTestId("findings-link");
    await expect(link).toHaveText("1 finding needs action");
    await link.click();
    await expect(page.getByTestId("findings-anchor")).toBeFocused();
    await expect(page.getByTestId("alert-daemon-check-failed")).toBeInViewport();
    await expect(page).toHaveURL(/pagespeed_global_admin\/(#\/overview)?$/);
    await expect(page.getByRole("heading", { level: 1, name: "Overview" })).toBeVisible();
    await page.setViewportSize({ width: 1280, height: 720 });
    // The findings follow the tiles.
    const tiles = (await page.getByTestId("overview-tiles").boundingBox())!;
    const findings = (await page.getByTestId("alerts").boundingBox())!;
    expect(findings.y).toBeGreaterThanOrEqual(tiles.y + tiles.height);
  });

  test("first run: Copy puts the check command on the clipboard and says so", async ({ page }) => {
    // The mocked origin is not a secure context: the clipboard API is stood in for.
    await page.addInitScript(() => {
      const w = window as unknown as { copied: string | null };
      w.copied = null;
      Object.defineProperty(navigator, "clipboard", {
        value: { writeText: async (text: string) => void (w.copied = text) },
        configurable: true,
      });
    });
    await open(page, "pagespeed_admin", healthy({
      stats_json: statsStarted(F.STATS_EMPTY, 2 * HOUR),
      "v1/daemon/health": F.NOT_CONFIGURED,
      "v1/daemon/stats": F.NOT_CONFIGURED,
    }));
    const command = (await page.getByTestId("overview-header-check").textContent())!.trim();
    await page.getByTestId("overview-header-copy").click();
    await expect(page.getByTestId("overview-header-copy-status")).toHaveText("Copied");
    expect(await page.evaluate(() => (window as unknown as { copied: string | null }).copied)).toBe(command);
    await expect(page.getByTestId("overview-header-copy")).toBeFocused();
  });

  test("first run: without the clipboard API, Copy falls back to a selected copy", async ({ page }) => {
    await page.addInitScript(() => {
      Object.defineProperty(navigator, "clipboard", { value: undefined, configurable: true });
      const w = window as unknown as { copied: string | null };
      w.copied = null;
      document.execCommand = (cmd: string) => {
        if (cmd !== "copy") return false;
        const area = document.querySelector("textarea[readonly]");
        w.copied = area instanceof HTMLTextAreaElement ? area.value : null;
        return true;
      };
    });
    await open(page, "pagespeed_admin", healthy({
      stats_json: statsStarted(F.STATS_EMPTY, 2 * HOUR),
      "v1/daemon/health": F.NOT_CONFIGURED,
      "v1/daemon/stats": F.NOT_CONFIGURED,
    }));
    const command = (await page.getByTestId("overview-header-check").textContent())!.trim();
    await page.getByTestId("overview-header-copy").click();
    await expect(page.getByTestId("overview-header-copy-status")).toHaveText("Copied");
    expect(await page.evaluate(() => (window as unknown as { copied: string | null }).copied)).toBe(command);
    // The helper's textarea is gone, and focus is back on the button.
    await expect(page.locator("textarea.visually-hidden")).toHaveCount(0);
    await expect(page.getByTestId("overview-header-copy")).toBeFocused();
  });

  test("right after a web server restart the optimizer's figures still lead: tiles, no first-run steps", async ({ page }) => {
    // The module's counters are zero again; the optimizer has been serving for hours.
    await open(page, "pagespeed_global_admin", steady({ stats_json: statsStarted(F.STATS_EMPTY, 20_000) }));
    await expect(page.getByTestId("health-summary")).toHaveText(
      "Working. The optimizer counted 242 optimized responses served from its cache, 673 KB saved since the optimizer started 3 h ago. " +
        "Nothing needs action.",
    );
    // The page agrees with the sentence: the tiles and the leading figure are there.
    await expect(page.getByTestId("overview-tiles")).toBeVisible();
    await expect(page.getByTestId("overview-lead-figure")).toHaveText("673 KB");
    await expect(page.getByTestId("tile-rewriting").getByTestId("warming-pill")).toBeVisible();
    // Not a first run: no onboarding, a plain line instead of a table of zeros.
    await expect(page.getByTestId("overview-empty")).toHaveCount(0);
    await expect(page.getByTestId("overview-next-steps")).toHaveCount(0);
    await expect(page.getByTestId("module-nothing-yet")).toHaveText(
      "The module has rewritten nothing since the web server started less than a minute ago.",
    );
    await expectNoJunk(page);
  });

  test("a failed module read over good figures: status unknown with the reason, and the notice above the stale tiles", async ({ page }) => {
    let fail = false;
    const good = statsStarted(F.STATS_GLOBAL, 26 * HOUR);
    await open(page, "pagespeed_global_admin", steady({
      stats_json: (call, request) => (fail ? { status: 500, body: { error: "internal" } } : good(call, request)),
    }));
    await expect(page.getByTestId("health-summary")).toContainText(/^Working\. /);
    await expect(page.locator("main .refresh-notice")).toHaveCount(0);
    fail = true;
    await Promise.all([
      page.waitForResponse((r) => r.url().includes("stats_json") && r.status() === 500),
      page.getByRole("button", { name: "Refresh", exact: true }).click(),
    ]);
    const verdict = page.getByTestId("health-summary");
    await expect(verdict).toHaveText(
      /^Status unknown\. The module statistics could not be read; the figures are from \d\d:\d\d:\d\d\.$/,
    );
    // Said once: the findings count does not repeat that the statistics are unavailable.
    await expect(verdict).not.toContainText("Module statistics unavailable");
    // Never "Nothing needs action" over figures that were not read, no green, and no figure in the sentence.
    await expect(verdict).not.toContainText("Nothing needs action");
    await expect(verdict).not.toContainText(/KB|MB/);
    await expect(page.getByTestId("health-strip")).not.toHaveClass(/health-strip-(ok|info)/);
    // The last good figures stay, under a notice that says why they are stale.
    await expect(page.getByTestId("module-bytes-saved")).toContainText("12.3 MB");
    const notice = page.locator("main .refresh-notice");
    await expect(notice).toHaveCount(1);
    await expect(notice).toContainText(/Could not refresh\. Showing figures from \d\d:\d\d:\d\d\./);
    await expect(notice).not.toContainText("most recent data");
    const noticeBox = (await notice.boundingBox())!;
    const tilesBox = (await page.getByTestId("overview-tiles").boundingBox())!;
    expect(noticeBox.y + noticeBox.height, "the notice is above the tiles").toBeLessThanOrEqual(tilesBox.y);
    // It answers again: the verdict and the figures are current, the notice is gone.
    fail = false;
    await page.getByRole("button", { name: "Refresh", exact: true }).click();
    await expect(verdict).toContainText(/^Working\. /);
    await expect(notice).toHaveCount(0);
  });

  test("the sentence's figures are not announced on every refresh: only the findings count is a status", async ({ page }) => {
    await open(page, "pagespeed_global_admin", steady());
    const verdict = page.getByTestId("health-summary");
    expect(await verdict.evaluate((el) => el.closest("[aria-live], [role=status], [role=alert], [role=log]") === null)).toBe(true);
    await expect(page.getByTestId("findings-summary")).toHaveAttribute("role", "status");
  });

  for (const [name, size] of [["desk", { width: 1440, height: 900 }], ["phone", { width: 390, height: 844 }]] as const) {
    const consoles = {
      "whole server": { admin: "pagespeed_global_admin", replies: () => steady() },
      "per host": {
        admin: "pagespeed_admin",
        replies: () => steady({ config: F.CONFIG_VHOST, stats_json: statsStarted(F.STATS_VHOST, 26 * HOUR) }),
      },
      "module only": {
        admin: "pagespeed_admin",
        replies: () =>
          steady({
            config: F.CONFIG_VHOST,
            stats_json: statsStarted(F.STATS_MODULE_ONLY, 26 * HOUR),
            "v1/daemon/health": F.NOT_CONFIGURED,
            "v1/daemon/stats": F.NOT_CONFIGURED,
          }),
      },
    } as const;
    for (const [consoleName, { admin, replies }] of Object.entries(consoles)) {
      test(`${name}, ${consoleName}: the verdict and the leading figure are in the first viewport`, async ({ page }) => {
        await page.setViewportSize(size);
        await open(page, admin, replies());
        await expect(page.getByTestId("health-summary")).toContainText(/^Working\. .*\d.* since /);
        expect(await inFirstViewport(page, "health-summary")).toBe(true);
        expect(await inFirstViewport(page, "overview-lead-figure")).toBe(true);
        await expect(page.getByTestId("overview-lead-figure")).toHaveText(/\d.*(B|KB|MB|GB)/);
      });
    }
  }
});

test.describe("Overview: the HTML cache in one line", () => {
  const SERVING = "Options\n  DaemonHtmlCache (dhc)   serve-cached-html\n";
  const HTML_VARS: Record<string, number> = {
    daemon_html_served_html: 26_705,
    daemon_html_agent_class_c3: 21_800,
    daemon_html_agent_class_c4: 47_406,
    daemon_html_lookup_served_agent: 8_100,
    daemon_html_lookup_served_browser: 18_452,
    daemon_html_lookup_miss_agent: 6_000,
    daemon_html_lookup_miss_browser: 12_558,
  };
  const base = (F.STATS_GLOBAL.body as { variables: Record<string, number> }).variables;
  const stats = (vars: Record<string, number>) =>
    F.ok({ variables: { ...base, ...vars, process_start_ms: Date.now() - 6 * 3_600_000 }, maxlength: 60, timestamp_ms: Date.now() });
  const config = (text: string) => F.ok({ config: text, effective_config: text, scope: "vhost", host: "site-a.test:80", per_host_statistics: true });
  const replies = (text: string, vars: Record<string, number>): Partial<Record<Leaf, Responder>> => ({
    ...F.allReplies(),
    config: config(text),
    stats_json: stats(vars),
    "v1/daemon/health": F.HEALTH_OK,
    "v1/daemon/stats": F.DAEMON_STATS,
    message_history: F.messageGroups([]),
  });

  test("under the tiles, it says what the cache served and links to the HTML cache page; Cache agrees", async ({ page }) => {
    await mockAdmin(page, "pagespeed_admin", replies(SERVING, HTML_VARS));
    await openConsole(page, "pagespeed_admin", "#/overview");
    const line = page.getByTestId("overview-html-cache");
    await expect(line).toHaveText(
      new RegExp(
        "^HTML cache \\(experimental\\): 39% of HTML pages answered were served from the cache " +
          "\\(26,705 of 69,206 since the web server started 6 h( \\d+ min)? ago\\); HTML cache hit rate 59% of 45,110 pages looked up\\.$",
      ),
    );
    const tiles = await page.getByTestId("overview-tiles").boundingBox();
    expect((await line.boundingBox())!.y).toBeGreaterThan(tiles!.y + tiles!.height);
    // Every page is still rewritten: the line never says a cached page skips the module.
    await expect(line).not.toContainText(/rewrit|skip|bypass|instead of/i);
    await page.evaluate(() => (window.location.hash = "#/caches"));
    await expect(page.getByTestId("cache-pages-served")).toHaveText("39%");
    await page.evaluate(() => (window.location.hash = "#/overview"));
    await line.getByRole("link", { name: "HTML cache (experimental)" }).click();
    await expect(page).toHaveURL(/#\/html-cache$/);
  });

  test("not shown where the HTML cache is not set to serve", async ({ page }) => {
    await mockAdmin(page, "pagespeed_admin", replies("Options\n  DaemonHtmlCache (dhc)   report-only\n", HTML_VARS));
    await openConsole(page, "pagespeed_admin", "#/overview");
    await expect(page.getByTestId("overview-tiles")).toBeVisible();
    await expect(page.getByTestId("overview-html-cache")).toHaveCount(0);
  });

  test("more pages served than the base counts: the pages served alone, as on the Cache page", async ({ page }) => {
    await mockAdmin(page, "pagespeed_admin", replies(SERVING, { daemon_html_served_html: 50, daemon_html_agent_class_c4: 40 }));
    await openConsole(page, "pagespeed_admin", "#/overview");
    const line = page.getByTestId("overview-html-cache");
    await expect(line).toHaveText(/^HTML cache \(experimental\): 50 pages served from the cache since the web server started 6 h( \d+ min)? ago\.$/);
    await expect(line).not.toContainText(/%|50 of 40/);
    await page.evaluate(() => (window.location.hash = "#/caches"));
    await expect(page.getByTestId("cache-pages-served")).toHaveText("50 pages served from the cache");
  });

  const tripped = F.ok({
    available: true,
    persisted: true,
    state: "content",
    mode: "serve-cached-html",
    unreadable: false,
    record: { generation: "3", state: "content", counter: "daemon_html_hit_forbidden_header", trip_time_s: 1790000000 },
    write_pending: false,
  });
  const states: Array<[string, Partial<Record<Leaf, Responder>>, RegExp]> = [
    ["stopped by its breaker", { html_cache_breaker: tripped }, /^Stopped by its breaker/],
    ["optimizer not connected", { "v1/daemon/health": F.UNREACHABLE, "v1/daemon/stats": F.UNREACHABLE }, /^Needs the optimizer, which is not connected\.$/],
    ["nothing served on a base of 20 or more", { stats_json: stats({ ...HTML_VARS, daemon_html_served_html: 0 }) }, /^Set to serve, but not serving\./],
  ];
  for (const [name, extra, rowText] of states) {
    test(`not shown where the Cache Summary's row says a state: ${name}`, async ({ page }) => {
      await mockAdmin(page, "pagespeed_admin", { ...replies(SERVING, HTML_VARS), ...extra });
      await openConsole(page, "pagespeed_admin", "#/overview");
      await expect(page.getByTestId("overview-tiles")).toBeVisible();
      await expect(page.getByTestId("health-summary")).not.toBeEmpty();
      await expect(page.getByTestId("overview-html-cache")).toHaveCount(0);
      await page.evaluate(() => (window.location.hash = "#/caches"));
      await expect(page.getByTestId("cache-pages-served")).toHaveText(rowText);
      await page.evaluate(() => (window.location.hash = "#/overview"));
      await expect(page.getByTestId("overview-tiles")).toBeVisible();
      await expect(page.getByTestId("overview-html-cache")).toHaveCount(0);
    });
  }

  test("not shown under 20 HTML pages answered", async ({ page }) => {
    await mockAdmin(page, "pagespeed_admin", replies(SERVING, { daemon_html_served_html: 4, daemon_html_agent_class_c4: 19 }));
    await openConsole(page, "pagespeed_admin", "#/overview");
    await expect(page.getByTestId("overview-tiles")).toBeVisible();
    await expect(page.getByTestId("overview-html-cache")).toHaveCount(0);
  });
});

test.describe("Overview time bases and scope", () => {
  const golden = (): Partial<Record<Leaf, Responder>> => ({
    ...F.allReplies(),
    config: F.CONFIG_GLOBAL,
    stats_json: F.STATS_JSON_GLOBAL,
    "v1/daemon/stats": F.OPT_STATS_PAGE,
  });

  test("the cache-serve line carries its percentage and caveat, and the tile links to Savings", async ({ page }) => {
    await mockAdmin(page, "pagespeed_global_admin", golden());
    await openConsole(page, "pagespeed_global_admin", "#/overview");
    const served = page.getByTestId("tile-served");
    await expect(served.locator(".stat-tile-value")).toContainText("%");
    // What the share is a share of, in plain words; the counter caveat (the
    // rate leans upward) stays one hover away, as on the Savings page.
    await expect(served).toContainText("CSS, JavaScript and image requests");
    await expect(served).not.toContainText(/cacheable|in-place|HEAD/);
    await expect(served.getByTestId("served-share")).toHaveAttribute(
      "title",
      "Requests for CSS, JavaScript and images that were answered with an optimized copy from the optimizer's cache. " +
        "Conditional and HEAD requests count as served.",
    );
    await expect(served.getByTestId("served-share").getByRole("link")).toHaveCount(0);
    const link = served.getByRole("link", { name: "Savings" });
    await expect(link).toHaveAttribute("href", "#/savings");
    await link.click();
    await expect(page).toHaveURL(/#\/savings$/);
  });

  test("both cards carry their own since stamps; the whole-server console needs no scope chips", async ({ page }) => {
    await mockAdmin(page, "pagespeed_global_admin", golden());
    await openConsole(page, "pagespeed_global_admin", "#/overview");
    await expect(page.getByTestId("module-card").locator(".scope-chip")).toHaveCount(0);
    await expect(page.getByTestId("optimizer-card").locator(".scope-chip")).toHaveCount(0);
    await expect(page.getByTestId("module-card").getByTestId("since-module")).toHaveCount(0);
    await expect(page.getByTestId("tile-rewriting").getByTestId("since-module")).toContainText("since the web server started");
    await expect(page.getByTestId("since-optimizer")).toContainText("since the optimizer started");
  });

  test("the per-host console mutes the optimizer card and names the host scope", async ({ page }) => {
    await mockAdmin(page, "pagespeed_admin", { ...golden(), config: F.CONFIG_VHOST });
    await openConsole(page, "pagespeed_admin", "#/overview");
    await expect(page.getByTestId("module-card").locator(".scope-chip")).toHaveCount(0);
    await expect(page.getByTestId("optimizer-card").locator(".scope-chip")).toHaveText("whole server");
    await expect(page.getByTestId("optimizer-card")).toHaveClass(/card-muted/);
    await expect(page.getByTestId("optimizer-scope-note").locator("a")).toHaveAttribute(
      "href",
      /pagespeed_global_admin\/#\/savings$/,
    );
  });
});

for (const scheme of ["light", "dark"] as const) {
  test.describe(`Overview muted per-host optimizer card (${scheme})`, () => {
    test.use({ colorScheme: scheme });
    test("is visibly set apart from the host's own card", async ({ page }) => {
      await mockAdmin(page, "pagespeed_admin", {
        ...F.allReplies(),
        config: F.CONFIG_VHOST,
        stats_json: F.STATS_JSON_GLOBAL,
        "v1/daemon/stats": F.OPT_STATS_PAGE,
      });
      await openConsole(page, "pagespeed_admin", "#/overview");
      const muted = page.getByTestId("optimizer-card");
      await expect(muted).toHaveClass(/card-muted/);
      await expect(muted).toHaveCSS("border-top-style", "dashed");
      await expect(page.getByTestId("module-card")).toHaveCSS("border-top-style", "solid");
      if (scheme === "dark") {
        const opacity = Number(await muted.evaluate((el) => getComputedStyle(el).opacity));
        expect(opacity).toBeLessThan(1);
      }
    });
  });
}

test.describe("Overview alerts", () => {
  // Take the next sample now and wait until its optimizer read was answered,
  // so consecutive refreshes are processed in order.
  const refresh = async (page: Page) => {
    await Promise.all([
      page.waitForResponse((r) => r.url().endsWith("/v1/daemon/stats")),
      page.getByRole("button", { name: "Refresh", exact: true }).click(),
    ]);
  };

  test("a plain warning keeps Working, in the warning colour, and the count says what needs action", async ({ page }) => {
    await open(page, "pagespeed_admin", healthy({ message_history: F.plainMessages([{ severity: "warning", message: F.ACL_LINE }]) }));
    await expect(page.getByTestId("alert-admin-exposed")).toBeVisible();
    await expect(page.getByTestId("health-summary")).toContainText(/^Working\. .* Warning 1 finding needs action\.$/);
    await expect(page.getByTestId("health-strip")).toHaveClass(/health-strip-warning/);
    await expect(page.getByTestId("health-dot")).toHaveClass(/status-dot-warning/);
  });

  test("healthy: no alerts, a healthy summary", async ({ page }) => {
    await open(page, "pagespeed_admin", healthy());
    await expect(page.getByTestId("findings-summary")).toHaveText("Nothing needs action");
    await expect(page.getByTestId("alerts")).toHaveCount(0);
  });

  test("daemon absent (unreachable): one warning linking to Optimizer status", async ({ page }) => {
    await open(page, "pagespeed_admin", healthy({ "v1/daemon/health": F.UNREACHABLE, "v1/daemon/stats": F.UNREACHABLE }));
    const alert = page.getByTestId("alert-daemon-unreachable");
    await expect(alert).toContainText("configured but not answering");
    await expect(page.getByTestId("alerts").locator('[data-testid^="alert-"]')).toHaveCount(1);
    // The banner is one polite live region; individual alerts do not each
    // re-announce on every poll.
    await expect(page.getByTestId("alerts")).toHaveAttribute("role", "status");
    await expect(page.getByTestId("alerts")).toHaveAttribute("aria-live", "polite");
    await expect(alert).not.toHaveAttribute("role", "alert");
    await expect(page.getByTestId("findings-summary")).toHaveText("1 finding needs action");
    // The product works at part strength: the word says so, in the warning colour.
    await expect(page.getByTestId("health-summary")).toContainText(
      /^Needs attention\. The optimizer is not answering\. The module keeps rewriting on its own/,
    );
    await expect(page.getByTestId("health-strip")).toHaveClass(/health-strip-warning/);
    await alert.getByRole("link", { name: "Details" }).click();
    await expect(page).toHaveURL(/#\/optimizer$/);
  });

  test("daemon absent (not configured): nothing to alert", async ({ page }) => {
    await open(page, "pagespeed_admin", healthy({ "v1/daemon/health": F.NOT_CONFIGURED, "v1/daemon/stats": F.NOT_CONFIGURED }));
    await expect(page.getByTestId("findings-summary")).toHaveText("Nothing needs action");
    await expect(page.getByTestId("alerts")).toHaveCount(0);
  });

  test("per-vhost and global consoles raise the same optimizer alert", async ({ page }) => {
    for (const admin of ["pagespeed_admin", "pagespeed_global_admin"] as const) {
      await page.unrouteAll({ behavior: "ignoreErrors" });
      await open(page, admin, healthy({ "v1/daemon/health": F.HEALTH_CHECK_FAILING }));
      await expect(page.getByTestId("alert-daemon-check-failed")).toContainText("Cache open");
    }
  });

  test("empty statistics: nothing to alert", async ({ page }) => {
    await open(page, "pagespeed_admin", healthy({ stats_json: F.STATS_EMPTY, "v1/daemon/stats": F.DAEMON_STATS_EMPTY }));
    await expect(page.getByTestId("findings-summary")).toHaveText("Nothing needs action");
  });

  test("optimizer below the floor (endpoint not provided): the update warning", async ({ page }) => {
    await open(page, "pagespeed_admin", healthy({ "v1/daemon/stats": F.UNSUPPORTED }));
    await expect(page.getByTestId("alert-daemon-outdated")).toContainText("(2.0.41) does not provide");
  });

  test("optimizer below the floor (version older than the minimum): the update warning", async ({ page }) => {
    await open(page, "pagespeed_admin", healthy({ "v1/daemon/health": F.HEALTH_BELOW_FLOOR }));
    await expect(page.getByTestId("alert-daemon-outdated")).toContainText("(2.0.3) is older than the oldest this console supports");
  });

  test("rate rule: fires on an increase between two samples, never on the first", async ({ page }) => {
    await open(page, "pagespeed_admin", healthy({ "v1/daemon/stats": (n) => F.daemonStats({ errorsTotal: n === 0 ? 5 : 8 }) }));
    await expect(page.getByTestId("alerts")).toHaveCount(0);
    await refresh(page);
    await expect(page.getByTestId("alert-error-rate")).toContainText("3 new errors (8 since it started)");
  });

  test("module fetch failures link to the module's messages in Logs", async ({ page }) => {
    await open(page, "pagespeed_admin", healthy({ stats_json: (n) => F.statsWithFetchFailures(n === 0 ? 0 : 2) }));
    await refresh(page);
    const alert = page.getByTestId("alert-fetch-failures");
    await expect(alert).toBeVisible();
    await alert.getByRole("link", { name: "Details" }).click();
    await expect(page).toHaveURL(/#\/logs\?source=module&level=warning$/);
  });

  test("errors rank before warnings", async ({ page }) => {
    await open(page, "pagespeed_admin", healthy({
      "v1/daemon/health": F.HEALTH_CHECK_FAILING,
      "v1/daemon/stats": F.daemonStats({ originMisconfiguration: 2 }),
    }));
    const alerts = page.getByTestId("alerts").locator('[data-testid^="alert-"]');
    await expect(alerts).toHaveCount(2);
    await expect(alerts.first()).toHaveAttribute("data-testid", "alert-daemon-check-failed");
    await expect(page.getByTestId("findings-summary")).toHaveText("2 findings need action");
  });

  // Weakly ordered by design: a regular 5 s refresh can consume a responder
  // index, so the "still hidden" check may pass because the condition already
  // cleared. The acknowledgement semantics are pinned exactly by the alert
  // tracker's own unit tests; this test pins the wiring (button, re-arm,
  // final reappearance).
  test("acknowledgement: stays hidden while the condition holds, returns after it clears", async ({ page }) => {
    // Samples 0-1: condition holds; 2: clears; 3 and later: holds again.
    await open(page, "pagespeed_admin", healthy({
      "v1/daemon/stats": (n) => F.daemonStats({ originMisconfiguration: n === 2 ? 0 : 2 }),
    }));
    const alert = page.getByTestId("alert-origin-misconfiguration");
    await expect(alert).toBeVisible();
    await alert.getByRole("button", { name: /^Acknowledge / }).click();
    await expect(alert).toHaveCount(0);
    await expect(page.getByTestId("findings-summary")).toHaveText("Nothing needs action · 1 acknowledged");
    await refresh(page);
    await expect(alert).toHaveCount(0);
    await refresh(page);
    await refresh(page);
    // A regular 5 s refresh may interleave; it only moves the sequence on.
    await expect(alert).toBeVisible({ timeout: 12_000 });
  });

  test("an acknowledgement survives moving to another page and back", async ({ page }) => {
    await open(page, "pagespeed_admin", healthy({ "v1/daemon/stats": F.daemonStats({ originMisconfiguration: 2 }) }));
    await page.getByTestId("alert-origin-misconfiguration").getByRole("button", { name: /^Acknowledge / }).click();
    await page.getByRole("link", { name: "About", exact: true }).click();
    await page.getByRole("link", { name: "Overview", exact: true }).click();
    await expect(page.getByTestId("module-card")).toBeVisible();
    await expect(page.getByTestId("alert-origin-misconfiguration")).toHaveCount(0);
  });
});

// What changed since this browser's last visit: a record in localStorage per
// console, compared once per page open with the first good answer.
test.describe("Overview since your last visit", () => {
  const PREFIX = "pagespeed.console.lastVisit:";
  // A web server that started at a fixed time, as a real one reports it on every read.
  const START = 1_789_900_000_000;
  const body = F.STATS_GLOBAL.body as { variables: Record<string, number> };
  const STATS = F.ok({ ...body, variables: { ...body.variables, process_start_ms: START } });
  const replies = () => healthy({ stats_json: STATS });

  async function stored(page: Page): Promise<Record<string, Record<string, unknown>>> {
    return page.evaluate((prefix) => {
      const out: Record<string, Record<string, unknown>> = {};
      for (const k of Object.keys(localStorage)) if (k.startsWith(prefix)) out[k] = JSON.parse(localStorage.getItem(k) ?? "null");
      return out;
    }, PREFIX);
  }

  // Moves the stored record into the past and lets `change` alter what it says.
  async function age(page: Page, change: Record<string, unknown>) {
    await page.evaluate(
      ({ prefix, change }) => {
        for (const k of Object.keys(localStorage)) {
          if (!k.startsWith(prefix)) continue;
          const r = JSON.parse(localStorage.getItem(k) ?? "{}");
          localStorage.setItem(k, JSON.stringify({ ...r, at: r.at - 6 * 86_400_000, ...change }));
        }
      },
      { prefix: PREFIX, change },
    );
  }

  test("a first visit shows nothing and stores one record for this console", async ({ page }) => {
    await open(page, "pagespeed_global_admin", replies());
    await expect(page.getByTestId("health-summary")).toBeVisible();
    await expect(page.getByTestId("since-last-visit")).toHaveCount(0);
    await expect.poll(async () => Object.keys(await stored(page))).toEqual([
      `${PREFIX}http://console.test/pagespeed_global_admin:global`,
    ]);
    const record = Object.values(await stored(page))[0];
    expect(record.moduleStart).toBe(START);
    expect(record.optimizer).toBe("2.0.41");
    expect(typeof record.config).toBe("string");
    // The next page open with nothing changed: still nothing to say.
    await page.reload();
    await expect(page.getByTestId("module-card")).toBeVisible();
    await expect(page.getByTestId("health-summary")).toBeVisible();
    await expect(page.getByTestId("since-last-visit")).toHaveCount(0);
  });

  test("names a restart, a configuration change and an upgrade, under the verdict", async ({ page }) => {
    await open(page, "pagespeed_global_admin", replies());
    await expect.poll(async () => Object.keys(await stored(page)).length).toBe(1);
    // The last visit saw a web server that started a day before this one.
    await age(page, { moduleStart: START - 86_400_000, config: "0".repeat(32), optimizer: "2.0.40" });
    await page.reload();
    const line = page.getByTestId("since-last-visit");
    await expect(line).toHaveText(
      "Since your last visit 6 d ago: the web server restarted or reloaded, the configuration changed and the optimizer changed from 2.0.40 to 2.0.41.",
    );
    // Directly under the verdict, before the tiles.
    const strip = await page.getByTestId("health-strip").boundingBox();
    const box = await line.boundingBox();
    const tiles = await page.getByTestId("overview-tiles").boundingBox();
    expect(box!.y).toBeGreaterThan(strip!.y + strip!.height - 1);
    expect(box!.y + box!.height).toBeLessThan(tiles!.y + 1);
    // Further refreshes neither re-store the record nor change the line.
    const after = Object.values(await stored(page))[0].at;
    await page.getByRole("button", { name: "Refresh", exact: true }).click();
    await page.getByRole("button", { name: "Refresh", exact: true }).click();
    expect(Object.values(await stored(page))[0].at).toBe(after);
    await expect(line).toContainText("the web server restarted");
    // Back on the Overview from another page: the same comparison.
    await page.getByRole("link", { name: "About", exact: true }).click();
    await page.getByRole("link", { name: "Overview", exact: true }).click();
    await expect(page.getByTestId("since-last-visit")).toContainText("the web server restarted");
    // The next page open compares with this one: nothing changed since.
    await page.reload();
    await expect(page.getByTestId("health-summary")).toBeVisible();
    await expect(page.getByTestId("since-last-visit")).toHaveCount(0);
  });

  test("the whole-server console and a per-host console keep separate records", async ({ page }) => {
    await open(page, "pagespeed_admin", healthy({ config: F.CONFIG_VHOST, stats_json: F.STATS_VHOST }));
    await expect.poll(async () => Object.keys(await stored(page))).toEqual([
      `${PREFIX}http://console.test/pagespeed_admin:host=www.example.test:80`,
    ]);
  });

  test("server down at open: the visit waits for the configuration's answer and is stored under its scope", async ({ page }) => {
    let down = true;
    await mockAdmin(page, "pagespeed_admin", healthy({ config: F.CONFIG_VHOST, stats_json: F.STATS_VHOST }), { down: () => down });
    await openConsole(page, "pagespeed_admin");
    await expect(page.getByTestId("health-summary")).toContainText("Status unknown");
    expect(await stored(page)).toEqual({});
    down = false;
    await page.getByTestId("connection-banner").getByRole("button", { name: "Try again" }).click();
    await expect(page.getByTestId("overview-scope")).toContainText("www.example.test:80");
    // Only the key a healthy open of this console uses: never the admin path's guess.
    await expect.poll(async () => Object.keys(await stored(page))).toEqual([
      `${PREFIX}http://console.test/pagespeed_admin:host=www.example.test:80`,
    ]);
    expect(typeof Object.values(await stored(page))[0].config).toBe("string");
  });

  test("a browser that refuses storage: the Overview renders, without the line", async ({ page }) => {
    await page.addInitScript(() => {
      Object.defineProperty(window, "localStorage", {
        configurable: true,
        get() {
          throw new Error("blocked");
        },
      });
    });
    const { errors } = await open(page, "pagespeed_global_admin", replies());
    await expect(page.getByTestId("health-summary")).toBeVisible();
    await expect(page.getByTestId("since-last-visit")).toHaveCount(0);
    expect(errors).toEqual([]);
  });
});

// "Why is this URL not optimized?" starts on Overview, on every console: a
// pasted URL and Enter reach the answer.
test.describe("Inspect a URL", () => {
  const CONSOLES: Array<[string, Admin, Partial<Record<Leaf, Responder>>]> = [
    ["whole-server console", "pagespeed_global_admin", { ...F.allReplies(), config: F.CONFIG_GLOBAL, "v1/daemon/cache/urls": F.URLS_UNSITED, "v1/daemon/cache/alternates": F.ALTERNATES_NOT_IN_INDEX }],
    ["per-vhost console", "pagespeed_admin", F.allReplies()],
    [
      "module-only server",
      "pagespeed_admin",
      {
        ...F.allReplies(),
        "v1/daemon/health": F.NOT_CONFIGURED,
        "v1/daemon/stats": F.NOT_CONFIGURED,
        "v1/daemon/cooldowns": F.NOT_CONFIGURED,
      },
    ],
  ];
  for (const [name, admin, replies] of CONSOLES) {
    test(`${name}: a pasted URL reaches its answer in two interactions`, async ({ page }) => {
      await open(page, admin, { ...replies, cache: F.cacheWithLookup() });
      const input = page.getByRole("searchbox", { name: "Inspect a URL" });
      await input.fill("  https://www.example.test/a.css ");
      await input.press("Enter");
      await expect(page).toHaveURL(/#\/urls\/detail\?url=%2Fa\.css&host=www\.example\.test&scheme=https$/);
      await expect(page.getByTestId("url-detail-url")).toHaveText("https://www.example.test/a.css");
      await expect(page.getByTestId("url-verdict")).toBeVisible();
      await expect(page.getByTestId("url-cache-holds")).toBeVisible();
      // Back returns to Overview.
      await page.goBack();
      await expect(page.getByRole("heading", { level: 1, name: "Overview" })).toBeVisible();
    });
  }

  test("the button does what Enter does", async ({ page }) => {
    await open(page, "pagespeed_admin", { ...F.allReplies(), cache: F.cacheWithLookup() });
    await page.getByTestId("inspect-url").fill("http://www.example.test/img/hero.png?v=2#top");
    await page.getByRole("button", { name: "Inspect", exact: true }).click();
    await expect(page.getByTestId("url-detail-url")).toHaveText("http://www.example.test/img/hero.png?v=2");
  });

  test("text that is not a full URL stays put and says what is expected", async ({ page }) => {
    const { mock } = await open(page, "pagespeed_admin", F.allReplies());
    const input = page.getByTestId("inspect-url");
    const problem = page.getByTestId("inspect-url-problem");
    await expect(problem).toHaveText("");
    await input.fill("www.example.test/a.css");
    await input.press("Enter");
    await expect(problem).toHaveText("Enter a full URL, starting with http:// or https://.");
    await expect(input).toHaveAttribute("aria-invalid", "true");
    await expect(input).toBeFocused();
    await expect(page.getByRole("heading", { level: 1, name: "Overview" })).toBeVisible();
    // Typing again clears the line; an empty box does nothing.
    await input.fill("");
    await expect(problem).toHaveText("");
    await input.press("Enter");
    await expect(problem).toHaveText("");
    await expect(page).toHaveURL(/\/pagespeed_admin\/(#\/overview)?$/);
    // Nothing was looked up.
    expect(mock.calls("cache")).toBe(0);
  });

  test("the input is there while the server is not answering, and with findings above it", async ({ page }) => {
    await open(page, "pagespeed_global_admin", healthy({ "v1/daemon/health": F.UNREACHABLE, "v1/daemon/stats": F.UNREACHABLE }));
    await expect(page.getByTestId("inspect-url")).toBeVisible();
  });
});

test("a console marked public says what it is in one line under the tiles, links only to pages with data, and can be hidden", async ({ page }) => {
  const text = "Version: 18: on\n\nOptions\n  PublicAdminAccess (paa)                True\n";
  await mockAdmin(page, "pagespeed_global_admin", {
    ...F.allReplies(),
    config: { status: 200, body: { config: text, effective_config: text, scope: "global", host: "" } },
  });
  await openConsole(page, "pagespeed_global_admin", "#/overview");
  const intro = page.getByTestId("public-intro");
  await expect(intro.getByTestId("public-intro-links")).toHaveText(
    "Public console of a live web server. Figures are real. Most restart from zero when the web server restarts. " +
      "Start with Savings or Cache. What this console shows",
  );
  await expect(intro).not.toContainText("purging");
  // The verdict comes first: the line sits under the tiles.
  const verdictBox = (await page.getByTestId("health-strip").boundingBox())!;
  const introBox = (await intro.boundingBox())!;
  expect(introBox.y).toBeGreaterThan(verdictBox.y + verdictBox.height);
  // No statistics log configured: no Graphs link. An optimizer answers: Cache.
  await expect(intro.getByRole("link", { name: "Savings" })).toHaveAttribute("href", "#/savings");
  await expect(intro.getByRole("link", { name: "Graphs" })).toHaveCount(0);
  await expect(intro.getByRole("link", { name: "Cache" })).toHaveAttribute("href", "#/caches");
  // The sentences that say what the module and the optimizer are live on About.
  await expect(intro.getByRole("link", { name: "What this console shows" })).toHaveAttribute("href", "#/about");
  await intro.getByTestId("public-intro-hide").click();
  await expect(page.getByTestId("public-intro")).toHaveCount(0);
  await page.reload();
  await expect(page.getByTestId("health-summary")).toBeVisible();
  await expect(page.getByTestId("public-intro")).toHaveCount(0);
});

test("a public console with a statistics log offers Graphs; without an optimizer, no Optimizer status", async ({ page }) => {
  const text = "Options\n  PublicAdminAccess (paa)   True\n  StatisticsLogging (asle)   True\n";
  await mockAdmin(page, "pagespeed_global_admin", {
    ...F.allReplies(),
    cache: F.CACHE_STRUCTURE_PURGE_ON,
    config: { status: 200, body: { config: text, effective_config: text, scope: "global", host: "" } },
    "v1/daemon/health": F.NOT_CONFIGURED,
    "v1/daemon/stats": F.NOT_CONFIGURED,
  });
  await openConsole(page, "pagespeed_global_admin", "#/overview");
  const intro = page.getByTestId("public-intro");
  await expect(intro.getByTestId("public-intro-links")).toContainText("Start with Savings or Graphs.");
  await expect(intro.getByRole("link", { name: "Graphs" })).toBeVisible();
  await expect(intro.getByRole("link", { name: "Optimizer status" })).toHaveCount(0);
});

test("a private console shows no public intro", async ({ page }) => {
  await mockAdmin(page, "pagespeed_admin", F.allReplies());
  await openConsole(page, "pagespeed_admin", "#/overview");
  await expect(page.getByTestId("health-summary")).toBeVisible();
  await expect(page.getByTestId("public-intro")).toHaveCount(0);
});

test("a per-site console shows what the optimizer's cache saved for its site, labelled as including compression", async ({ page }) => {
  const daemon = F.OPT_STATS_PAGE.body as Record<string, unknown>;
  const byHost = daemon.serve_savings_by_host as Record<string, unknown>;
  await mockAdmin(page, "pagespeed_admin", {
    ...F.allReplies(),
    "v1/daemon/stats": { status: 200, body: { ...daemon, serve_savings_by_host: { ...byHost, site: "static.example.com" } } },
  });
  await openConsole(page, "pagespeed_admin", "#/overview");
  const site = page.getByTestId("site-optimizer-savings");
  await expect(site).toContainText("391 KB");
  await expect(site).toContainText("2 responses for static.example.com, compression included");
  await expect(page.getByTestId("tile-cache").getByRole("heading")).toHaveText("Counted by the optimizer");
  await expect(page.getByTestId("health-summary")).toContainText(
    "The optimizer's cache saved 391 KB more on 2 responses for static.example.com",
  );
});

test("the unusable-resources tile says what the counters know: a part of its number, and a counter of its own", async ({ page }) => {
  const stats = F.STATS_VHOST.body as { variables: Record<string, number> };
  await mockAdmin(page, "pagespeed_admin", {
    ...F.allReplies(),
    stats_json: {
      status: 200,
      body: {
        ...stats,
        variables: {
          ...stats.variables,
          num_resource_fetch_successes: 1194,
          num_resource_fetch_failures: 10,
          url_input_resource_recent_uncacheable_failure: 7,
          curl_fetch_ultimate_failure: 3,
        },
      },
    },
  });
  await openConsole(page, "pagespeed_admin", "#/overview");
  const tile = page.getByTestId("tile-fetch-failures");
  await expect(tile.getByRole("heading")).toHaveText("Resources the module could not use");
  await expect(tile.getByTestId("module-fetch-failures")).toHaveText("10 of 1,204 fetched");
  await expect(tile.getByTestId("module-fetch-failures-remembered")).toHaveText("Remembered as not cacheable, counted separately: 7.");
  await expect(tile.getByTestId("module-fetch-failures-network")).toHaveText("Fetches that failed at the network level: 3.");
  await expect(tile).not.toContainText("includ");
});

test("an address that names no page says so on the Overview; a known or retired one does not", async ({ page }) => {
  await mockAdmin(page, "pagespeed_admin", F.allReplies());
  await openConsole(page, "pagespeed_admin", "#/nope");
  const notice = page.getByTestId("unknown-address");
  await expect(notice.locator("p")).toHaveText("No page at that address. This is the Overview.");
  await expect(page.getByRole("heading", { level: 1, name: "Overview" })).toBeVisible();
  await notice.getByRole("button", { name: "Dismiss" }).click();
  await expect(page.getByTestId("unknown-address")).toHaveCount(0);
  await page.evaluate(() => (window.location.hash = "#/overview"));
  await expect(page.getByTestId("health-summary")).toBeVisible();
  await expect(page.getByTestId("unknown-address")).toHaveCount(0);
  // A retired address goes to its new home, with no notice.
  await page.evaluate(() => (window.location.hash = "#/messages"));
  await expect(page).toHaveURL(/#\/logs\?source=module$/);
  await expect(page.getByTestId("unknown-address")).toHaveCount(0);
});

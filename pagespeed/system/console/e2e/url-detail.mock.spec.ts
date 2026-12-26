// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.

// The URL detail view: every state, mocked end to end, including binary
// variant previews through the content leaf, the module's two content
// slots and busy (429) retries.
// Self-contained (support/mock-admin.ts); run after build.sh.

import { expect, test, type Page } from "@playwright/test";
import * as F from "./support/fixtures";
import { mockAdmin, openConsole, type Reply, type Responder } from "./support/mock-admin";

test.use({ locale: "en-US", timezoneId: "UTC" });

// The route for https://www.example.test/hero.png: path, host, scheme.
const DETAIL_HASH = "#/urls/detail?url=%2Fhero.png&host=www.example.test&scheme=https";
// A rewritten URL: the only kind the module's lookup answers for.
const REWRITTEN_HASH = "#/urls/detail?url=%2Fa.css.pagespeed.cf.x.css&host=www.example.test&scheme=https";

async function ready(page: Page) {
  await expect(page.getByRole("heading", { level: 1 })).toBeVisible();
  await expect(page.locator("main .loading")).toHaveCount(0);
}

// The index of a cache not partitioned by site: a key without a site is complete.
const globalDetail = (alternates: Responder | undefined, content: Responder = F.CONTENT_HERO) => ({
  ...F.allReplies(),
  config: F.CONFIG_GLOBAL,
  "v1/daemon/cache/urls": F.URLS_UNSITED,
  "v1/daemon/cache/alternates": alternates,
  "v1/daemon/cache/content": content,
});

// A cache partitioned by site: the optimizer answers only for HERO_SITE.
const SITED_HASH = `${DETAIL_HASH}&site=${F.HERO_SITE}`;
/** The address a URL index row links to: the sited key, marked as the index's own row. */
const LISTED_HASH = `${SITED_HASH}&from=index`;
const onlyWithSite =
  (reply: Responder, sites: Array<string | null> = []): Responder =>
  (call, request) => {
    const site = request.url.searchParams.get("site");
    sites.push(site);
    if (site !== F.HERO_SITE) return F.ALTERNATES_NOT_IN_INDEX;
    return typeof reply === "function" ? reply(call, request) : reply;
  };

async function expectAllPreviewsLoaded(page: Page, timeout = 5_000) {
  const imgs = page.getByTestId("variant-previews").locator("img");
  await expect(imgs).toHaveCount(3, { timeout });
  for (const img of await imgs.all()) {
    await expect
      .poll(async () => img.evaluate((el: HTMLImageElement) => el.naturalWidth), { timeout })
      .toBe(1);
  }
}

test("a cooldown banner separates its reason and remaining time", async ({ page }) => {
  const hero = F.ALTERNATES_HERO.body as Record<string, unknown>;
  await mockAdmin(
    page,
    "pagespeed_global_admin",
    globalDetail(F.ok({ ...hero, cooldown: { reason: "processing", remaining_seconds: 42 } })),
  );
  await openConsole(page, "pagespeed_global_admin", DETAIL_HASH);
  await ready(page);
  await expect(page.getByTestId("url-detail-cooldown")).toHaveText("On hold (Processing), 42 s remaining.");
});

test("renders the variants, badges and image previews", async ({ page }) => {
  const admin = await mockAdmin(page, "pagespeed_global_admin", globalDetail(F.ALTERNATES_HERO));
  await openConsole(page, "pagespeed_global_admin", DETAIL_HASH);
  await ready(page);
  await expect(page.getByTestId("url-detail-url")).toHaveText("https://www.example.test/hero.png");
  await expect(page.getByTestId("url-detail-status")).toHaveText("Complete");
  await expect(page.getByTestId("variants-table")).toContainText("WebP");
  await expect(page.getByTestId("variants-table")).toContainText("92.5");
  await expect(page.getByTestId("variants-table")).toContainText("2x+");
  await expect(page.getByTestId("variants-table")).toContainText("Photo");
  // Variants only; the bookkeeping records and their ids sit under a closed "Internal records".
  await expect(page.getByTestId("variants-table")).not.toContainText("Content hash record");
  await expect(page.getByTestId("variants-table").getByRole("columnheader", { name: "ID" })).toHaveCount(0);
  await expect(page.getByTestId("url-detail-count")).toHaveText("3");
  const internal = page.getByTestId("url-internal-records");
  await expect(internal).not.toHaveAttribute("open", "");
  await internal.locator("summary").click();
  await expect(internal).toContainText("Content hash record");
  // The column names and the quality column's meaning.
  const heads = page.getByTestId("variants-table").locator("thead th");
  await expect(heads).toHaveText([/^Format/, "Viewport", "Density", "Data saver", "Compression", "Content type", /^Size/, /^Quality/, /^Responses/, /^Last served/, "Stored"]);
  await expect(heads.nth(7)).toHaveAttribute("title", "Visual quality score (SSIMULACRA2), 0 to 100. 70 and up is good.");
  await expect(page.getByTestId("variant-previews")).toContainText("31.5% smaller");
  await expect(page.getByTestId("variant-previews")).toContainText("Visual quality 92.5 (good)");
  await expect(page.getByTestId("url-detail-raw").locator("summary")).toHaveText("Raw record (JSON)");
  // Three image variants (the sentinel has no preview), each from the
  // content leaf, with alt text and the measured size.
  await expectAllPreviewsLoaded(page);
  const imgs = page.getByTestId("variant-previews").locator("img");
  await expect(imgs.first()).toHaveAttribute("alt", /https:\/\/www\.example\.test\/hero\.png/);
  await expect(imgs.first()).toHaveAttribute("src", /v1\/daemon\/cache\/content\?url=%2Fhero\.png&hostname=www\.example\.test&scheme=https&alternate_id=\d/);
  await expect(page.getByTestId("variant-previews")).toContainText("1×1");
  expect(admin.calls("v1/daemon/cache/content")).toBe(3);
});

test("previews load within the module's two content slots", async ({ page }) => {
  // The mock enforces the module's slots (two concurrent content reads,
  // a third gets 429) and holds each image 300 ms, so three parallel
  // loads would collide; the page's queue never lets them.
  const admin = await mockAdmin(page, "pagespeed_global_admin", globalDetail(F.ALTERNATES_HERO), {
    oneInFlight: true,
    delayMs: { "v1/daemon/cache/content": 300 },
  });
  await openConsole(page, "pagespeed_global_admin", DETAIL_HASH);
  await ready(page);
  await expectAllPreviewsLoaded(page);
  expect(admin.busyReplies("v1/daemon/cache/content")).toBe(0);
});

test("a busy content leaf is retried and the previews still load", async ({ page }) => {
  await mockAdmin(page, "pagespeed_global_admin", globalDetail(F.ALTERNATES_HERO, F.contentBusyOnce()));
  await openConsole(page, "pagespeed_global_admin", DETAIL_HASH);
  await ready(page);
  await expectAllPreviewsLoaded(page, 10_000); // each retries once, after 1 s
});

test("a content leaf that stays busy says so, with a way to try again", async ({ page }) => {
  test.setTimeout(45_000); // three retries (1 s + 2 s + 4 s) per preview, two previews at a time
  await mockAdmin(page, "pagespeed_global_admin", globalDetail(F.ALTERNATES_HERO, F.CONTENT_ALWAYS_BUSY));
  await openConsole(page, "pagespeed_global_admin", DETAIL_HASH);
  await ready(page);
  const first = page.getByTestId("preview-0");
  await expect(first).toContainText("The server is busy.", { timeout: 20_000 });
  await expect(first.getByRole("button", { name: "Try again" })).toBeVisible();
  await expect(first.locator("img")).toHaveCount(0); // no broken-image icon
});

test("a busy (429) refresh keeps the variants table and the previews", async ({ page }) => {
  let busy = false;
  await mockAdmin(page, "pagespeed_global_admin", {
    ...globalDetail(F.ALTERNATES_HERO),
    "v1/daemon/cache/alternates": () => (busy ? F.BUSY : F.ALTERNATES_HERO),
  });
  await openConsole(page, "pagespeed_global_admin", DETAIL_HASH);
  await ready(page);
  await expect(page.getByTestId("variants-table")).toBeVisible();
  await expectAllPreviewsLoaded(page);
  // Another tab holds the daemon's one in-flight alternates read: this
  // page's refresh gets a 429. The poller's busy rule keeps the last view.
  busy = true;
  await Promise.all([
    page.waitForResponse(
      (r) => r.url().includes("/v1/daemon/cache/alternates") && r.status() === 429,
    ),
    page.getByRole("button", { name: "Refresh", exact: true }).click(),
  ]);
  await page.waitForTimeout(150); // let the page process the answer
  await expect(page.getByTestId("variants-table")).toBeVisible();
  await expect(page.getByTestId("url-detail-url")).toHaveText("https://www.example.test/hero.png");
  await expect(page.getByTestId("variant-previews").locator("img")).toHaveCount(3);
  await expect(page.locator("main [role='alert']")).toHaveCount(0);
  await expect(page.getByTestId("refresh-notice")).toHaveCount(0);
  // A busy answer is not a failure: the next refresh recovers on its own.
  busy = false;
  await page.getByRole("button", { name: "Refresh", exact: true }).click();
  await expect(page.getByTestId("variants-table")).toBeVisible();
});

test("an entry the optimizer holds nothing for says so", async ({ page }) => {
  await mockAdmin(page, "pagespeed_global_admin", globalDetail(F.ALTERNATES_NOT_IN_INDEX));
  await openConsole(page, "pagespeed_global_admin", DETAIL_HASH);
  await ready(page);
  await expect(page.getByTestId("url-verdict")).toHaveText(/^No record\. The optimizer returned no record for this URL\./);
  await expect(page.getByTestId("url-holds-stored-page")).toHaveText("Stored page Not found.");
  await expect(page.getByTestId("url-holds-optimized-files")).toHaveText("Optimized files Not found.");
  // The verdict says it; no second empty state repeats it.
  await expect(page.getByTestId("url-detail-not-found")).toHaveCount(0);
});

test("a module without the cache leaves explains instead of erroring", async ({ page }) => {
  // An unmocked leaf answers like a module that lacks it: 404 without a reason code.
  await mockAdmin(page, "pagespeed_global_admin", globalDetail(undefined));
  await openConsole(page, "pagespeed_global_admin", DETAIL_HASH);
  await ready(page);
  await expect(page.getByTestId("url-detail-no-support")).toContainText("This module version cannot show");
});

test("an optimizer below the floor is named with the minimum version", async ({ page }) => {
  await mockAdmin(page, "pagespeed_global_admin", {
    ...globalDetail(F.ALTERNATES_NOT_IN_INDEX),
    "v1/daemon/health": F.HEALTH_BELOW_FLOOR,
  });
  await openConsole(page, "pagespeed_global_admin", DETAIL_HASH);
  await ready(page);
  await expect(page.getByTestId("url-detail-below-floor")).toContainText("2.0.3");
  await expect(page.getByTestId("url-detail-below-floor")).toContainText("2.0.41");
  // A too-old optimizer's "no record" says nothing about the URL.
  await expect(page.getByTestId("url-verdict")).toHaveText("Unknown. The optimizer's record could not be read.");
});

test("an unreachable daemon renders the shared empty state", async ({ page }) => {
  await mockAdmin(page, "pagespeed_global_admin", globalDetail(F.UNREACHABLE));
  await openConsole(page, "pagespeed_global_admin", DETAIL_HASH);
  await ready(page);
  const state = page.getByTestId("url-detail-unreachable");
  await expect(state.locator(".empty-title")).toHaveText("Optimizer not answering");
  await expect(state).toContainText("The optimizer is configured but not answering.");
  // The transport's words stay out of the page.
  await expect(state).not.toContainText(/HTTP \d{3}|daemon_|unreachable/);
  await expect(page.getByTestId("url-verdict")).toHaveText("Unknown. The optimizer is not answering.");
  // A read that failed: the card's rows say so, with the cause.
  await expect(page.getByTestId("url-holds-stored-page")).toHaveText(/^Stored page Not readable from this console\. \S/);
});

test("a garbage alternates reply shows no NaN or undefined", async ({ page }) => {
  await mockAdmin(page, "pagespeed_global_admin", globalDetail(F.ALTERNATES_MALFORMED));
  await openConsole(page, "pagespeed_global_admin", DETAIL_HASH);
  await ready(page);
  // No variant to show: no status, no count and no empty table.
  await expect(page.getByTestId("url-detail-status")).toHaveCount(0);
  await expect(page.getByTestId("variants-table")).toHaveCount(0);
  await expect(page.locator("main")).not.toContainText("NaN");
  await expect(page.locator("main")).not.toContainText("undefined");
});

// ── Inspect a URL: the module's half on every console ────────────────

// https://www.example.test/a.css: MESSAGES names it once ("Fetch of ... failed").
const CSS_HASH = "#/urls/detail?url=%2Fa.css&host=www.example.test&scheme=https";
const CSS_LOGS = "q=https%3A%2F%2Fwww.example.test%2Fa.css";

test("purging off: no link to purge, which would drop the URL on arrival", async ({ page }) => {
  await mockAdmin(page, "pagespeed_global_admin", { ...globalDetail(F.ALTERNATES_HERO), cache: F.cacheWithLookup(F.LOOKUP_CURRENT) });
  await openConsole(page, "pagespeed_global_admin", DETAIL_HASH);
  await ready(page);
  await expect(page.getByTestId("url-holds-stored-page")).toBeVisible();
  await expect(page.getByTestId("url-purge-link")).toHaveCount(0);
});

test("whole-server console, a URL the optimizer does not hold: what the cache holds, and no reasons", async ({ page }) => {
  await mockAdmin(page, "pagespeed_global_admin", {
    ...globalDetail(F.ALTERNATES_NOT_IN_INDEX),
    cache: F.cacheWithLookup(undefined, F.CACHE_STRUCTURE_PURGE_ON),
  });
  await openConsole(page, "pagespeed_global_admin", CSS_HASH);
  await ready(page);
  await expect(page.getByTestId("url-detail-url")).toHaveText("https://www.example.test/a.css");
  await expect(page.getByTestId("url-verdict")).toHaveText(/^No record\. /);
  // What the cache holds: the optimizer's two rows from its answer, the module's two not asked for an original URL.
  await expect(page.getByTestId("url-holds-stored-page")).toContainText("Not found.");
  for (const id of ["rewrite-result", "rewritten-file"])
    await expect(page.getByTestId(`url-holds-${id}`)).toContainText("Not applicable: the module's lookup answers only for rewritten URLs.");
  await expect(page.getByTestId("url-module-log").getByRole("link")).toHaveAttribute(
    "href",
    `#/logs?source=module&level=debug&${CSS_LOGS}`,
  );
  // The card's foot: the Cache page's Purge view, with this URL in its field.
  const purge = page.getByTestId("url-purge-link").getByRole("link");
  await expect(purge).toHaveText("Purge this URL");
  await expect(purge).toHaveAttribute("href", "#/caches?view=purge&url=https%3A%2F%2Fwww.example.test%2Fa.css");
  await expect(page.getByTestId("url-optimizer-log").getByRole("link")).toHaveAttribute(
    "href",
    `#/logs?source=optimizer&level=debug&${CSS_LOGS}`,
  );
  // No evidence the URL was seen: no list of reasons.
  await expect(page.getByTestId("url-reasons")).toHaveCount(0);
  // Nothing whole-server to point at: this is that console.
  await expect(page.getByTestId("url-detail-per-vhost")).toHaveCount(0);
  await expect(page.getByRole("navigation").locator("a[aria-current='page']")).toHaveText(/URLs/);
});

test("a URL on hold after a failed store says so and links its optimizer log, without the general reasons", async ({ page }) => {
  await mockAdmin(page, "pagespeed_global_admin", {
    ...globalDetail(F.ALTERNATES_NOT_IN_INDEX),
    cache: F.cacheWithLookup(),
    "v1/daemon/cooldowns": F.ok({
      cooldowns: [
        { url: "/a.css", hostname: "other.example.test", scheme: "https", reason: "processing", remaining_seconds: 9 },
        { url: "/a.css", hostname: "www.example.test", scheme: "https", reason: "write_failure", remaining_seconds: 42 },
      ],
    }),
  });
  await openConsole(page, "pagespeed_global_admin", CSS_HASH);
  await ready(page);
  const verdict = page.getByTestId("url-verdict");
  await expect(verdict).toHaveText("On hold. The optimizer could not store the result. It tries again in 42 s. Optimizer log");
  await expect(verdict.getByRole("link", { name: "Optimizer log" })).toHaveAttribute(
    "href",
    `#/logs?source=optimizer&level=debug&${CSS_LOGS}`,
  );
  // The verdict names the reason and links the log: no list of usual reasons under it.
  await expect(page.getByTestId("url-reasons")).toHaveCount(0);
});

test("a URL whose stored copy is being rechecked says so, without the reasons", async ({ page }) => {
  await mockAdmin(page, "pagespeed_global_admin", {
    ...globalDetail(F.ALTERNATES_NOT_IN_INDEX),
    cache: F.cacheWithLookup(),
    "v1/daemon/cooldowns": F.ok({
      cooldowns: [{ url: "/a.css", hostname: "www.example.test", scheme: "https", reason: "revalidation", remaining_seconds: 5 }],
    }),
  });
  await openConsole(page, "pagespeed_global_admin", CSS_HASH);
  await ready(page);
  await expect(page.getByTestId("url-verdict")).toHaveText(
    "Being rechecked. The optimizer holds it for a few seconds before it looks at the page again, for example while the page's CSS is not yet cached.",
  );
  await expect(page.getByTestId("url-reasons")).toHaveCount(0);
});

// ── A cache partitioned by site ──────────────────────────────────────

test("a pasted URL on a cache partitioned by site gets the answer its list row gets", async ({ page }) => {
  const sites: Array<string | null> = [];
  const lists: URLSearchParams[] = [];
  const admin = await mockAdmin(page, "pagespeed_global_admin", {
    ...globalDetail(onlyWithSite(F.ALTERNATES_HERO, sites), onlyWithSite(F.CONTENT_HERO)),
    "v1/daemon/cache/urls": (call, request) => {
      lists.push(request.url.searchParams);
      return F.URLS_HERO_SITED(call, request);
    },
  });
  await openConsole(page, "pagespeed_global_admin", "#/overview");
  await page.getByTestId("inspect-url").fill("https://www.example.test/hero.png");
  await page.getByTestId("inspect-url").press("Enter");
  await ready(page);
  await expect(page.getByTestId("url-verdict")).toHaveText(/^Optimized\./);
  expect(new URL(page.url()).hash).toBe(SITED_HASH);
  // One row of the host's index, asked for once.
  expect(admin.calls("v1/daemon/cache/urls")).toBe(1);
  expect(lists[0].get("hostname")).toBe("www.example.test");
  expect(lists[0].get("limit")).toBe("1");
  expect(sites.every((s) => s === F.HERO_SITE)).toBe(true);
  // The previews carry the site too.
  await expectAllPreviewsLoaded(page);
  for (const img of await page.getByTestId("variant-previews").locator("img").all()) {
    expect(await img.getAttribute("src")).toContain(`site=${F.HERO_SITE}`);
  }
  // The same host again, from the Overview: no second read of the index.
  await page.evaluate(() => (window.location.hash = "#/overview"));
  await page.getByTestId("inspect-url").fill("https://www.example.test/hero.png");
  await page.getByTestId("inspect-url").press("Enter");
  await ready(page);
  expect(admin.calls("v1/daemon/cache/urls")).toBe(1);
});

test("an unsited deep link ends on the sited address, and the way back survives the rewrite", async ({ page }) => {
  const sites: Array<string | null> = [];
  const admin = await mockAdmin(page, "pagespeed_global_admin", {
    ...globalDetail(onlyWithSite(F.ALTERNATES_HERO, sites), onlyWithSite(F.CONTENT_HERO)),
    "v1/daemon/cache/urls": F.URLS_HERO_SITED,
  });
  const logs = "#/logs?source=module&level=debug&q=hero";
  await openConsole(page, "pagespeed_global_admin", logs);
  await expect(page.getByRole("heading", { level: 1, name: "Logs" })).toBeVisible();
  const health = admin.calls("v1/daemon/health");
  const stats = admin.calls("stats_json");
  await page.evaluate((hash) => (window.location.hash = hash), DETAIL_HASH);
  await ready(page);
  await expect(page.getByTestId("url-verdict")).toHaveText(/^Optimized\./);
  expect(new URL(page.url()).hash).toBe(SITED_HASH);
  // The site is settled before the first read: the record is asked for once, under the sited key, and so is every other source.
  expect(sites).toEqual([F.HERO_SITE]);
  expect(admin.calls("v1/daemon/health") - health).toBe(1);
  expect(admin.calls("stats_json") - stats).toBe(1);
  await expect(page.getByTestId("url-back")).toHaveText(/Back to Logs/);
  await expect(page.getByTestId("url-back")).toHaveAttribute("href", logs);
  // The rewrite replaced the unsited entry: Back leaves the URL's page.
  await page.goBack();
  await expect(page.getByRole("heading", { level: 1, name: "Logs" })).toBeVisible();
});

test("a busy index is never 'no record' and never holds the page: the index is asked again in the background", async ({ page }) => {
  await page.clock.install();
  const sites: Array<string | null> = [];
  const mock = await mockAdmin(page, "pagespeed_global_admin", {
    ...globalDetail(onlyWithSite(F.ALTERNATES_HERO, sites)),
    "v1/daemon/cache/urls": { status: 429, body: { error: "busy" } },
  });
  await openConsole(page, "pagespeed_global_admin", DETAIL_HASH);
  await expect(page.getByRole("heading", { level: 1, name: "https://www.example.test/hero.png" })).toBeVisible();
  // What the address as given reads is shown at once, and nothing is concluded from the miss.
  await expect(page.getByTestId("url-verdict")).toHaveText(/^Still looking\. No record under the address as given\. The URL index is busy/);
  await expect(page.locator("main .loading")).toHaveCount(0);
  expect(sites).toEqual([null]);
  // The index is asked again every few seconds, five times in all, and then the page says it could not check.
  await expect.poll(() => mock.calls("v1/daemon/cache/urls")).toBe(1);
  for (let i = 2; i <= 5; i++) {
    await page.clock.runFor(3_000);
    await expect.poll(() => mock.calls("v1/daemon/cache/urls")).toBe(i);
  }
  await expect(page.getByTestId("url-verdict")).toHaveText("Unknown. Could not check the URL index. Try again.");
  expect(mock.calls("v1/daemon/cache/urls")).toBe(5);
  // The sources were read once under the key as given, not on every retry.
  expect(sites).toEqual([null]);
  await page.clock.runFor(60_000);
  expect(mock.calls("v1/daemon/cache/urls")).toBe(5);
  // "Try again" means Refresh: it asks the index again, without a reload.
  await page.getByRole("button", { name: "Refresh", exact: true }).click();
  await expect.poll(() => mock.calls("v1/daemon/cache/urls")).toBe(6);
  await expect(page.getByTestId("url-verdict")).toHaveText(/^Still looking\./);
});

test("a busy index that answers on a retry moves the page to the sited address", async ({ page }) => {
  await page.clock.install();
  let busy = true;
  await mockAdmin(page, "pagespeed_global_admin", {
    ...globalDetail(onlyWithSite(F.ALTERNATES_HERO), onlyWithSite(F.CONTENT_HERO)),
    "v1/daemon/cache/urls": (call, request) => (busy ? { status: 429, body: { error: "busy" } } : F.URLS_HERO_SITED(call, request)),
  });
  await openConsole(page, "pagespeed_global_admin", DETAIL_HASH);
  await expect(page.getByTestId("url-verdict")).toHaveText(/^Still looking\./);
  busy = false;
  await page.clock.runFor(3_000);
  await expect(page.getByTestId("url-verdict")).toHaveText(/^Optimized\./);
  expect(new URL(page.url()).hash).toBe(SITED_HASH);
});

test("a failed read of the index is 'could not check', never 'no record found'", async ({ page }) => {
  let fail = true;
  await mockAdmin(page, "pagespeed_global_admin", {
    ...globalDetail(onlyWithSite(F.ALTERNATES_HERO), onlyWithSite(F.CONTENT_HERO)),
    "v1/daemon/cache/urls": (call, request) =>
      fail ? { status: 403, body: { error: "forbidden" } } : F.URLS_HERO_SITED(call, request),
  });
  await openConsole(page, "pagespeed_global_admin", DETAIL_HASH);
  await ready(page);
  await expect(page.getByTestId("url-verdict")).toHaveText("Unknown. Could not check the URL index. Try again.");
  // Try again: Refresh resolves the site and the page lands on the sited address.
  fail = false;
  await page.getByRole("button", { name: "Refresh", exact: true }).click();
  await expect(page.getByTestId("url-verdict")).toHaveText(/^Optimized\./);
  expect(new URL(page.url()).hash).toBe(SITED_HASH);
});

test("a pasted URL whose host the index does not list: no record found, never 'not optimized yet'", async ({ page }) => {
  await mockAdmin(page, "pagespeed_global_admin", {
    ...globalDetail(F.ALTERNATES_NOT_IN_INDEX),
    "v1/daemon/cache/urls": F.urlsByHost([]),
  });
  await openConsole(page, "pagespeed_global_admin", DETAIL_HASH);
  await ready(page);
  await expect(page.getByTestId("url-verdict")).toHaveText(
    "No record found. A pasted address can miss a stored URL on this server. Open it from URLs to be sure.",
  );
  await expect(page.getByTestId("url-detail-not-found")).toHaveCount(0);
});

test("a listed URL whose record did not come back says so in neutral words, without reasons", async ({ page }) => {
  await mockAdmin(page, "pagespeed_global_admin", globalDetail(F.ALTERNATES_NOT_IN_INDEX));
  await openConsole(page, "pagespeed_global_admin", LISTED_HASH);
  await ready(page);
  const verdict = page.getByTestId("url-verdict");
  await expect(verdict).toHaveText(
    "No record returned. The URL index lists this URL, but no record came back for it this time. The page asks again every 30 seconds, and Refresh asks now.",
  );
  await expect(verdict).not.toHaveClass(/health-strip-(ok|info)/);
  await expect(page.getByTestId("url-reasons")).toHaveCount(0);
  await expect(page.getByTestId("url-detail-not-found")).toHaveCount(0);
  // The list's marker is in the address, so a reload says the same.
  await page.reload();
  await ready(page);
  await expect(verdict).toHaveText(/^No record returned\. /);
});

test("a pasted URL the console completed and the optimizer never stored stays 'no record' after a reload and as a shared link", async ({
  page,
  context,
}) => {
  const replies = {
    ...globalDetail(F.ALTERNATES_NOT_IN_INDEX),
    "v1/daemon/cache/urls": F.URLS_HERO_SITED,
  };
  await mockAdmin(page, "pagespeed_global_admin", replies);
  await openConsole(page, "pagespeed_global_admin", "#/overview");
  await page.getByTestId("inspect-url").fill("https://www.example.test/never.png");
  await page.getByTestId("inspect-url").press("Enter");
  await ready(page);
  const said =
    "No record. The optimizer returned no record for this URL. Check the spelling, request it once through this server, then press Refresh.";
  await expect(page.getByTestId("url-verdict")).toHaveText(said);
  // The site came from the host, not from this URL's row: the address carries no index marker.
  const hash = new URL(page.url()).hash;
  expect(hash).toContain(`site=${F.HERO_SITE}`);
  expect(hash).not.toContain("from=index");
  await page.reload();
  await ready(page);
  await expect(page.getByTestId("url-verdict")).toHaveText(said);
  // The same address opened by someone else.
  const other = await context.newPage();
  await mockAdmin(other, "pagespeed_global_admin", replies);
  await openConsole(other, "pagespeed_global_admin", hash);
  await ready(other);
  await expect(other.getByTestId("url-verdict")).toHaveText(said);
});

test("an optimized URL: what the cache holds, from the record and the module, without the reasons", async ({ page }) => {
  await mockAdmin(page, "pagespeed_global_admin", { ...globalDetail(F.ALTERNATES_HERO), cache: F.cacheWithLookup(F.LOOKUP_CURRENT, F.CACHE_STRUCTURE_PURGE_ON) });
  await openConsole(page, "pagespeed_global_admin", DETAIL_HASH);
  await ready(page);
  await expect(page.getByTestId("url-detail-status")).toHaveText("Complete");
  await expect(page.getByTestId("url-holds-stored-page")).toHaveText("Stored page Not found.");
  await expect(page.getByTestId("url-holds-optimized-files")).toHaveText(/^Optimized files Found\. \d+ optimized cop(y|ies) \(/);
  await expect(page.getByTestId("url-holds-rewrite-result")).toContainText("Not applicable");
  // One way to purge it: the Cache page's Purge view.
  await expect(page.getByTestId("url-cache-holds").getByRole("link", { name: /Purge/ })).toHaveText(["Purge this URL"]);
  // A link that searches the log, worded as one: not a heading over an empty list.
  await expect(page.getByTestId("url-module-log").getByRole("link")).toHaveText("Search the module log for this URL");
  await expect(page.getByTestId("url-optimizer-log").getByRole("link")).toHaveText("Search the optimizer log for this URL");
  await expect(page.getByTestId("url-reasons")).toHaveCount(0);
});

test("per-vhost console: the module's half is the answer, with one line on what the whole-server console adds", async ({ page }) => {
  const logReads: string[] = [];
  page.on("request", (r) => {
    if (r.url().includes("/message_history") && !r.url().includes("grouped=1")) logReads.push(r.url());
  });
  const admin = await mockAdmin(page, "pagespeed_admin", { ...F.allReplies(), cache: F.cacheWithLookup() });
  await openConsole(page, "pagespeed_admin", CSS_HASH);
  await ready(page);
  // The optimizer's rows point at the whole-server console, in one wording.
  for (const id of ["stored-page", "optimized-files"]) {
    const row = page.getByTestId(`url-holds-${id}`);
    await expect(row.getByRole("link", { name: "Open it on the whole-server console." })).toHaveAttribute(
      "href",
      "/pagespeed_global_admin/#/urls/detail?url=%2Fa.css&host=www.example.test&scheme=https",
    );
  }
  await expect(page.getByTestId("url-holds-rewrite-result")).toContainText("Not applicable");
  await expect(page.getByTestId("url-module-log").getByRole("link")).toHaveAttribute(
    "href",
    `#/logs?source=module&level=debug&${CSS_LOGS}`,
  );
  await expect(page.getByTestId("url-reasons")).toHaveCount(0);
  await expect(page.getByTestId("url-detail-per-vhost")).toContainText("The whole-server console adds the optimizer's record of this URL");
  await expect(page.getByRole("link", { name: "whole-server console", exact: true })).toHaveAttribute(
    "href",
    "/pagespeed_global_admin/#/urls/detail?url=%2Fa.css&host=www.example.test&scheme=https",
  );
  // No optimizer data on a per-vhost console: nothing is asked, nothing is shown.
  await expect(page.getByTestId("url-optimizer-log")).toHaveCount(0);
  await expect(page.locator("main")).not.toContainText("Not in the optimizer's index");
  // The sidebar has no URLs entry here; the page lives under Overview, where its input is.
  await expect(page.getByRole("navigation").locator("a[aria-current='page']")).toHaveText(/Overview/);
  // The page keeps refreshing; once the scope is known the optimizer's
  // record is not requested (at most the one read that raced it). The
  // lookup's answer for an original URL cannot change, so it is asked once;
  // the module's log is linked, never read from here.
  await expect(page.getByRole("button", { name: /Auto-refresh · \d+ s/ })).toHaveAttribute("aria-pressed", "true");
  const asked = admin.calls("v1/daemon/cache/alternates");
  const read = admin.calls("v1/daemon/health");
  await page.getByRole("button", { name: "Refresh", exact: true }).click();
  await expect.poll(() => admin.calls("v1/daemon/health")).toBeGreaterThan(read);
  expect(admin.calls("v1/daemon/cache/alternates")).toBe(asked);
  expect(asked).toBeLessThanOrEqual(1);
  // One lookup, and one read of whether purging is on (for the purge link).
  expect(admin.calls("cache")).toBe(2);
  // The console's findings read the grouped log; this page reads none of it.
  expect(logReads).toEqual([]);
});

test("a URL the module holds an optimized result for is not listed with reasons it is not optimized", async ({ page }) => {
  await mockAdmin(page, "pagespeed_admin", { ...F.allReplies(), cache: F.cacheWithLookup(F.LOOKUP_OPTIMIZED) });
  await openConsole(page, "pagespeed_admin", DETAIL_HASH);
  await ready(page);
  await expect(page.getByTestId("url-verdict")).toHaveText("Optimized. The module rewrote it.");
  await expect(page.getByTestId("url-reasons")).toHaveCount(0);
  await expect(page.getByTestId("url-detail-per-vhost")).toBeVisible();
});

test("a current module result proves nothing by itself: kept says stored, not smaller, a silent one says unknown", async ({ page }) => {
  await mockAdmin(page, "pagespeed_admin", { ...F.allReplies(), cache: F.cacheWithLookup(F.LOOKUP_KEPT) });
  await openConsole(page, "pagespeed_admin", DETAIL_HASH);
  await ready(page);
  await expect(page.getByTestId("url-verdict")).toHaveText("Stored, not smaller. The module tried it and kept the original.");
  await expect(page.getByTestId("url-reasons")).toBeVisible();

  await mockAdmin(page, "pagespeed_admin", { ...F.allReplies(), cache: F.cacheWithLookup(F.LOOKUP_CURRENT) });
  await page.reload();
  await ready(page);
  // On a per-host console the optimizer's record is out of reach: say so, with the way there.
  const verdict = page.getByTestId("url-verdict");
  await expect(verdict).toHaveText(
    "On the whole-server console. The module has an up-to-date rewrite result for this URL. The optimizer's record of it, and any copy it stored, is listed there, not on this host's console.",
  );
  // The line below the answer links there.
  await expect(page.getByRole("link", { name: "whole-server console", exact: true })).toHaveAttribute(
    "href",
    /pagespeed_global_admin\/#\/urls\/detail\?url=%2Fhero\.png/,
  );
  // Unknown is no evidence the URL was seen: no reasons.
  await expect(page.getByTestId("url-reasons")).toHaveCount(0);
});

test("a per-vhost 403 that arrives before the scope is known is final; the module's half keeps refreshing", async ({ page }) => {
  // A renamed admin path looks whole-server until /config answers: the first read asks the optimizer.
  const admin = await mockAdmin(page, "pagespeed_admin", { ...F.allReplies(), cache: F.cacheWithLookup() }, { delayMs: { config: 600 } });
  await openConsole(page, "pagespeed_admin", CSS_HASH);
  await ready(page);
  await expect(page.getByTestId("url-holds-stored-page")).toContainText("Open it on the whole-server console.");
  const asked = admin.calls("v1/daemon/cache/alternates");
  await page.getByRole("button", { name: "Refresh", exact: true }).click();
  await page.getByRole("button", { name: "Refresh", exact: true }).click();
  await expect(page.getByTestId("url-holds-stored-page")).toContainText("Open it on the whole-server console.");
  expect(admin.calls("v1/daemon/cache/alternates")).toBe(asked);
  expect(asked).toBeLessThanOrEqual(1);
});

test("a server without an optimizer: the module's answer is the whole answer, with nowhere else to send the reader", async ({ page }) => {
  await mockAdmin(page, "pagespeed_admin", {
    ...F.allReplies(),
    cache: F.cacheWithLookup(),
    "v1/daemon/health": F.NOT_CONFIGURED,
    "v1/daemon/stats": F.NOT_CONFIGURED,
    "v1/daemon/cooldowns": F.NOT_CONFIGURED,
  });
  await openConsole(page, "pagespeed_admin", CSS_HASH);
  await ready(page);
  await expect(page.getByTestId("url-verdict")).toHaveText(
    "Unknown. The module's lookup answers only for rewritten URLs, and no optimizer is configured.",
  );
  await expect(page.getByTestId("url-holds-stored-page")).toHaveText("Stored page Not applicable: no optimizer is configured.");
  await expect(page.getByTestId("url-holds-rewrite-result")).toContainText("Not applicable: the module's lookup answers only for rewritten URLs.");
  await expect(page.getByTestId("url-reasons")).toHaveCount(0);
  await expect(page.getByTestId("url-detail-per-vhost")).toHaveText(
    "No optimizer is configured for this server; the module optimizes on its own. The module's answer is the whole answer.",
  );
  await expect(page.getByRole("link", { name: "whole-server console", exact: true })).toHaveCount(0);
  await expect(page.locator("main")).not.toContainText(/unreachable|HTTP [45]\d\d/);
});

test("whole-server console without an optimizer: no link to an optimizer log that does not exist", async ({ page }) => {
  await mockAdmin(page, "pagespeed_global_admin", {
    ...globalDetail(F.NOT_CONFIGURED),
    cache: F.cacheWithLookup(),
    "v1/daemon/health": F.NOT_CONFIGURED,
    "v1/daemon/cooldowns": F.NOT_CONFIGURED,
  });
  await openConsole(page, "pagespeed_global_admin", CSS_HASH);
  await ready(page);
  // The same sentence as on a per-vhost console, and nothing that reads as a fault.
  await expect(page.getByTestId("url-detail-per-vhost")).toHaveText(
    "No optimizer is configured for this server; the module optimizes on its own. The module's answer is the whole answer.",
  );
  await expect(page.getByTestId("url-detail-unreachable")).toHaveCount(0);
  await expect(page.locator("main")).not.toContainText(/HTTP [45]\d\d|unreachable/);
  await expect(page.getByTestId("url-optimizer-log")).toHaveCount(0);
  await expect(page.getByTestId("url-cache-holds")).toBeVisible();
  await expect(page.getByTestId("url-reasons")).toHaveCount(0);
});

test("the module's refusals are said in words: another host's URL, a lookup that does not answer", async ({ page }) => {
  await mockAdmin(page, "pagespeed_admin", { ...F.allReplies(), cache: F.cacheWithLookup(F.LOOKUP_OTHER_HOST) });
  await openConsole(page, "pagespeed_admin", "#/urls/detail?url=%2Fa.css.pagespeed.cf.x.css&host=other.example.test&scheme=https");
  await ready(page);
  await expect(page.getByTestId("url-holds-rewrite-result").locator("dd")).toContainText(
    "Not readable from this console. This URL belongs to another host; that host's console answers for it.",
  );
  // A rewritten URL keeps "Look up as" whatever the lookup answered.
  await expect(page.getByLabel("Look up as")).toBeVisible();

  // The structure where a lookup answer was expected: no result is invented.
  await mockAdmin(page, "pagespeed_admin", F.allReplies());
  await openConsole(page, "pagespeed_admin", REWRITTEN_HASH);
  await page.reload();
  await ready(page);
  await expect(page.getByTestId("url-holds-rewrite-result")).toContainText("No answer. The module did not answer the lookup.");
  await expect(page.locator("main")).not.toContainText(/HTTP [45]\d\d|NaN|undefined/);
});

test("a busy module lookup keeps the last answer", async ({ page }) => {
  let busy = false;
  const admin = await mockAdmin(page, "pagespeed_admin", {
    ...F.allReplies(),
    cache: (_n, request) => (request.url.searchParams.has("url") ? (busy ? F.BUSY : F.LOOKUP_OPTIMIZED) : F.CACHE_STRUCTURE),
  });
  await openConsole(page, "pagespeed_admin", REWRITTEN_HASH);
  await ready(page);
  await expect(page.getByTestId("url-holds-rewritten-file")).toContainText("The module has an up-to-date rewritten copy of this URL.");
  await expect(page.getByTestId("url-reasons")).toHaveCount(0);
  busy = true;
  const before = admin.calls("cache");
  await page.getByRole("button", { name: "Refresh", exact: true }).click();
  await expect.poll(() => admin.calls("cache")).toBeGreaterThan(before);
  await expect(page.getByTestId("url-holds-rewritten-file")).toContainText("The module has an up-to-date rewritten copy of this URL.");
});

test("missing or invalid entry parameters never issue a request", async ({ page }) => {
  const admin = await mockAdmin(page, "pagespeed_global_admin", globalDetail(F.ALTERNATES_HERO));
  for (const hash of [
    "#/urls/detail?url=https%3A%2F%2Fwww.example.test%2Fhero.png&host=www.example.test&scheme=https",
    "#/urls/detail?url=%2Fhero.png&scheme=https",
    "#/urls/detail?url=%2Fhero.png&host=www.example.test&scheme=ftp",
  ]) {
    await openConsole(page, "pagespeed_global_admin", hash);
    await ready(page);
    await expect(page.getByTestId("url-detail-misuse")).toHaveText("No URL to inspect Enter a full URL below, or pick one from URLs.");
    // The way forward is on the page: the input that leads here.
    await expect(page.getByTestId("inspect-url")).toBeVisible();
    // Nothing to refresh without a URL: the header offers no auto-refresh,
    // no manual refresh and no update stamp.
    await expect(page.getByRole("button", { name: /Auto-refresh · \d+ s/ })).toHaveCount(0);
    await expect(page.getByRole("button", { name: "Refresh", exact: true })).toHaveCount(0);
    await expect(page.getByTestId("page-updated")).toHaveCount(0);
  }
  expect(admin.calls("v1/daemon/cache/alternates")).toBe(0);
});

test("duplicate variant ids render as separate rows and previews", async ({ page }) => {
  const hero = F.ALTERNATES_HERO.body as { alternates: Record<string, unknown>[] };
  const webp = hero.alternates.find((a) => a.alternate_id === 1) as Record<string, unknown>;
  await mockAdmin(
    page,
    "pagespeed_global_admin",
    globalDetail({
      status: 200,
      body: {
        url: "/hero.png",
        hostname: "www.example.test",
        scheme: "https",
        cache_key: "https://www.example.test/hero.png",
        count: 2,
        chain_length: 2,
        alternates: [webp, webp],
      },
    }),
  );
  await openConsole(page, "pagespeed_global_admin", DETAIL_HASH);
  await ready(page);
  // The daemon sent alternate 1 twice: both rows and both previews render
  // (distinct each keys); no keyed-each breakage.
  await expect(page.getByTestId("url-detail-count")).toHaveText("2");
  await expect(page.getByTestId("variants-table").locator("tbody tr")).toHaveCount(2);
  await expect(page.getByTestId("variant-previews").locator("figure")).toHaveCount(2);
});

test("the variants table sorts from the keyboard", async ({ page }) => {
  await mockAdmin(page, "pagespeed_global_admin", globalDetail(F.ALTERNATES_HERO));
  await openConsole(page, "pagespeed_global_admin", DETAIL_HASH);
  await ready(page);
  // Default: hits descending — webp (1042) first.
  const firstRow = page.getByTestId("variants-table").locator("tbody tr").first();
  await expect(firstRow).toContainText("WebP");
  await page.getByRole("button", { name: "Size" }).focus();
  await page.keyboard.press("Enter");
  // A numeric column opens descending: the 45,210-byte original first.
  // The original's format badge names its format, not its bytes.
  await expect(page.getByTestId("variants-table").locator("tbody tr").first()).toContainText("SAME FORMAT");
  // A second activation reverses the order: ascending, the smallest variant first.
  await page.keyboard.press("Enter");
  await expect(page.getByTestId("variants-table").locator("tbody tr").first()).toContainText("AVIF");
});

test("with no counter above zero the counters card says so; a missing record leaves no second empty state", async ({ page }) => {
  const at = Date.now();
  const stats = F.ok({ variables: { process_start_ms: at - 3_600_000, resource_url_domain_rejections: 0 }, maxlength: 4, timestamp_ms: at });
  await mockAdmin(page, "pagespeed_global_admin", {
    ...globalDetail(F.ALTERNATES_NOT_IN_INDEX),
    stats_json: stats,
    cache: F.cacheWithLookup(F.LOOKUP_OPTIMIZED),
  });
  await openConsole(page, "pagespeed_global_admin", REWRITTEN_HASH);
  await ready(page);
  await expect(page.getByTestId("url-verdict")).toHaveText(/^Optimized\. The module rewrote it\./);
  await expect(page.locator("main")).not.toContainText("Not in the optimizer's index");
  await expect(page.locator("main")).not.toContainText("The optimizer holds nothing for");
  await mockAdmin(page, "pagespeed_global_admin", { ...globalDetail(F.ALTERNATES_NOT_IN_INDEX), stats_json: stats, cache: F.cacheWithLookup() });
  await openConsole(page, "pagespeed_global_admin", DETAIL_HASH);
  await ready(page);
  await expect(page.getByTestId("url-verdict")).toHaveText(/^No record\. /);
  await expect(page.getByTestId("url-counters-none")).toHaveText("No counter shows a file left as it is.");
});

test("the whole-server console gives no verdict on another host's URL it looked up with its own host's settings", async ({ page }) => {
  const NOTHING = { value: "Metadata cache key:rname/cf_abc/https://www.example.test/a.css@x@_\ncache_ok:false\ncan_revalidate:false\n" };
  const open = async (lookup: Reply, record: Responder = F.ALTERNATES_NOT_IN_INDEX) => {
    await mockAdmin(page, "pagespeed_global_admin", { ...globalDetail(record), cache: F.cacheWithLookup(lookup) });
    await openConsole(page, "pagespeed_global_admin", REWRITTEN_HASH);
    await page.reload();
    await ready(page);
  };
  const verdict = page.getByTestId("url-verdict");
  const link = page.getByTestId("url-verdict-host");
  const HOST_PAGE = "https://www.example.test/pagespeed_admin/#/urls/detail?url=%2Fa.css.pagespeed.cf.x.css&host=www.example.test&scheme=https";
  // A module that does not say whose settings it used.
  await open(F.ok(NOTHING));
  await expect(verdict).toHaveText(
    "Unknown. This console looked it up with the settings of its own host, so its answer does not count for a URL of another host. Open it on www.example.test's own console",
  );
  await expect(verdict).not.toContainText("spelling");
  await expect(link).toHaveAttribute("href", HOST_PAGE);
  // One that used the settings of the URL's own host: its answer is the answer.
  await open(F.ok({ ...NOTHING, site: "www.example.test" }));
  await expect(verdict).toHaveText(/^No record\. The optimizer returned no record for this URL, and the module has no up-to-date rewritten copy of it\./);
  await expect(link).toHaveCount(0);
  // One whose only site has no host name: it answered from there, and the page says so.
  await open(F.ok({ ...NOTHING, site: "" }));
  await expect(verdict).toHaveText(
    "Unknown. The module found nothing in the only site it knows on this server, where it looks whatever the host name in the address. If another site serves this host name, that site's own console answers.",
  );
  // No link: such a module answers for every host, so the name proves nothing.
  await expect(link).toHaveCount(0);
  await expect(page.getByTestId("url-holds-rewrite-result")).toHaveText(/Unknown\.\s*(Look up as|$)/);
  await open(F.ok({ value: "Metadata cache key:k\ncache_ok:true\ncan_revalidate:false\n", site: "" }));
  await expect(page.getByTestId("url-holds-rewrite-result")).toContainText(
    "The module has an up-to-date rewrite result for this URL. It looked in the only site it knows on this server, whatever the host name in the address.",
  );
  // One that declines: said as an answer, not as a failed read.
  await open({ status: 404, body: { success: false, error: "No site of this server has this host name.", reason: "host_not_configured" } });
  await expect(verdict).toHaveText(
    "Unknown. No site on this server is configured with exactly this host name, so nothing was looked up. If a wildcard or default site serves this name, open that host's own console.",
  );
  await expect(link).toHaveCount(0);
  // The two rows do not say it again.
  await expect(page.getByTestId("url-holds-rewrite-result")).toHaveText(/Not readable from this console\.\s*(Look up as|$)/);
  await expect(page.getByTestId("url-holds-rewritten-file")).toHaveText(/Not readable from this console\.\s*$/);
  await expect(page.locator("main")).not.toContainText("HTTP 404");
  await open({ status: 404, body: { success: false, error: "The module is off for this host.", reason: "site_not_active" } });
  await expect(verdict).toHaveText("Not optimized. The module is turned off for this host.");
  await expect(link).toHaveCount(0);
  // With a record the verdict is the optimizer's: the rows give the module's reason themselves.
  await open(F.ok(NOTHING), F.ALTERNATES_HERO);
  await expect(verdict).toHaveText(/^Optimized\./);
  for (const row of ["url-holds-rewrite-result", "url-holds-rewritten-file"])
    await expect(page.getByTestId(row)).toContainText("Not readable from this console. This console looked it up with the settings of its own host");
});

test("one image skipped under load is listed with no advice to add capacity", async ({ page }) => {
  const at = Date.now();
  const stats = F.ok({
    variables: { process_start_ms: at - 3_600_000, image_rewrites_dropped_due_to_load: 1, image_rewrites: 17 },
    maxlength: 2,
    timestamp_ms: at,
  });
  const record = F.ok({ alternates: [{ alternate_id: 1, is_sentinel: false, format: "original", content_type: "image", size: 500, original_size: 500 }] });
  await mockAdmin(page, "pagespeed_global_admin", { ...globalDetail(record), stats_json: stats });
  await openConsole(page, "pagespeed_global_admin", DETAIL_HASH);
  await ready(page);
  const line = page.getByTestId("url-counter-load");
  await expect(line).toContainText("Images skipped under load: 1.");
  await expect(line).toContainText("No change needed (17 rewritten): more capacity is worth it from 10 skipped and 5% of image work.");
  await expect(line).not.toContainText("add capacity");
});

test("an open question: what this server's counters say, with a check to run, in place of the usual reasons", async ({ page }) => {
  const at = Date.now();
  const stats = F.ok({
    variables: { process_start_ms: at - 3_600_000, resource_url_domain_rejections: 12, num_cache_control_not_rewritable_resources: 3, css_filter_parse_failures: 0 },
    maxlength: 4,
    timestamp_ms: at,
  });
  const record = F.ok({ alternates: [{ alternate_id: 1, is_sentinel: false, format: "original", content_type: "image", size: 500, original_size: 500 }] });
  await mockAdmin(page, "pagespeed_global_admin", { ...globalDetail(record), stats_json: stats });
  await openConsole(page, "pagespeed_global_admin", DETAIL_HASH);
  await ready(page);
  await expect(page.getByTestId("url-verdict")).toHaveText(/^Stored, not smaller\. /);
  const card = page.getByTestId("url-counters");
  await expect(card).toContainText("These are whole-server counts, not a verdict on this URL.");
  await expect(page.getByTestId("url-counter-reasons").getByRole("listitem")).toHaveCount(2);
  await expect(page.getByTestId("url-counter-domain")).toContainText("Domain not authorized: 12.");
  await expect(page.getByTestId("url-counter-domain").getByRole("link")).toHaveAttribute("href", "#/savings?section=holding-back&reason=domain");
  await expect(page.getByTestId("url-check-command")).toHaveText("curl -sI 'https://www.example.test/hero.png'");
  await expect(card).toContainText("Cache-Control");
  // A counter says more than the generic list: the list is not shown.
  await expect(page.getByTestId("url-reasons")).toHaveCount(0);

  // SVG and ICO files need nothing: a note, not a reason, and it explains no other file.
  await mockAdmin(page, "pagespeed_global_admin", {
    ...globalDetail(record),
    stats_json: F.ok({ variables: { process_start_ms: at - 3_600_000, image_rewrites_dropped_mime_type_unknown: 26 }, maxlength: 2, timestamp_ms: at }),
  });
  await page.reload();
  await ready(page);
  await expect(page.getByTestId("url-counter-image-format")).toContainText("Unrecognized image format: 26. SVG and ICO files count here and need nothing.");
  await expect(page.getByTestId("url-counter-image-format").locator("strong")).toHaveCount(0);
  await expect(page.getByTestId("url-reasons").getByRole("listitem")).toHaveCount(4);

  // No counter above zero: the generic list stays, the check line too.
  await mockAdmin(page, "pagespeed_global_admin", { ...globalDetail(record), stats_json: F.ok({ variables: { process_start_ms: at - 3_600_000 }, maxlength: 1, timestamp_ms: at }) });
  await page.reload();
  await ready(page);
  await expect(page.getByTestId("url-counter-reasons")).toHaveCount(0);
  await expect(page.getByTestId("url-check-command")).toBeVisible();
  await expect(page.getByTestId("url-reasons").getByRole("listitem")).toHaveCount(4);
});

test("a page: the verdict first, then help for a page that looks wrong in place of the resource reasons", async ({ page }) => {
  await mockAdmin(page, "pagespeed_global_admin", { ...globalDetail(F.ALTERNATES_NOT_IN_INDEX), cache: F.cacheWithLookup() });
  await openConsole(page, "pagespeed_global_admin", "#/urls/detail?url=%2Fblog%2Fpost%3Fid%3D7&host=www.example.test&scheme=https");
  await ready(page);
  await expect(page.getByTestId("url-verdict")).toBeVisible();
  const help = page.getByTestId("url-page-help");
  await expect(help.getByRole("heading")).toHaveText("If this page looks wrong");
  await expect(page.getByTestId("url-page-off")).toHaveAttribute("href", "https://www.example.test/blog/post?id=7&PageSpeed=off");
  await expect(page.getByTestId("url-page-filter")).toHaveText("https://www.example.test/blog/post?id=7&PageSpeedFilters=-{filter}");
  await expect(help).toContainText("(if request options are allowed on this server)");
  await expect(help.getByTestId("snippet-neutral")).toContainText("Disallow");
  await expect(page.getByTestId("url-counters")).toHaveCount(0);
  await expect(page.getByTestId("url-reasons")).toHaveCount(0);
  const top = async (testid: string) => (await page.getByTestId(testid).boundingBox())?.y ?? 0;
  expect(await top("url-verdict")).toBeLessThan(await top("url-page-help"));
  // A file gets no such card.
  await openConsole(page, "pagespeed_global_admin", CSS_HASH);
  await ready(page);
  await expect(page.getByTestId("url-page-help")).toHaveCount(0);
});

test("what a client gets: one sentence per accepted format, naming the clients a variant is for, and the lookup asks as the chosen client", async ({ page }) => {
  const agents: Array<string | null> = [];
  await mockAdmin(page, "pagespeed_global_admin", {
    ...globalDetail(F.ALTERNATES_HERO),
    cache: (_n, request) => {
      if (!request.url.searchParams.has("url")) return F.CACHE_STRUCTURE;
      agents.push(request.url.searchParams.get("user_agent"));
      return F.LOOKUP_OPTIMIZED;
    },
  });
  await openConsole(page, "pagespeed_global_admin", DETAIL_HASH);
  await ready(page);
  await expect(page.getByTestId("url-client-gets")).toHaveText(
    "Mobile browsers on high-density screens with data saver that accept AVIF get 27.5 KB. " +
      "Desktop browsers on standard-density screens without data saver that accept WebP get 30.3 KB. The original is 44.2 KB.",
  );
  // An original URL: the module's rows do not apply, so there is nothing to look up as.
  await expect(page.getByTestId("url-look-as")).toHaveCount(0);

  await openConsole(page, "pagespeed_global_admin", REWRITTEN_HASH);
  await ready(page);
  const select = page.getByLabel("Look up as");
  await expect(select).toHaveValue("desktop");
  await expect.poll(() => agents.at(-1)).toMatch(/Windows NT/);
  await select.selectOption("phone");
  await expect.poll(() => agents.at(-1)).toMatch(/Mobile/);
  await select.selectOption("custom");
  await page.getByTestId("url-look-as-custom").fill("ExampleBot/1.0");
  await page.getByRole("button", { name: "Look up", exact: true }).click();
  await expect.poll(() => agents.at(-1)).toBe("ExampleBot/1.0");
});

for (const answer of ["busy", "error"] as const) {
  test(`a lookup that is ${answer === "busy" ? "busy" : "refused with a 500"} leaves "Look up as" in place, with the focus`, async ({ page }) => {
    await mockAdmin(page, "pagespeed_global_admin", {
      ...globalDetail(F.ALTERNATES_HERO),
      cache: (_n, request) => {
        if (!request.url.searchParams.has("url")) return F.CACHE_STRUCTURE;
        if (request.url.searchParams.get("user_agent") !== "ExampleBot/1.0") return F.LOOKUP_OPTIMIZED;
        return answer === "busy" ? F.BUSY : { status: 500, body: { error: "internal" } };
      },
    });
    await openConsole(page, "pagespeed_global_admin", REWRITTEN_HASH);
    await ready(page);
    await page.getByLabel("Look up as").selectOption("custom");
    const field = page.getByTestId("url-look-as-custom");
    await field.fill("ExampleBot/1.0");
    await field.press("Enter");
    const row = page.getByTestId("url-holds-rewrite-result");
    if (answer === "busy") {
      await expect(row).toContainText("The server is running another lookup; try again in a moment.");
    } else {
      await expect(row).toContainText("Not readable from this console.");
    }
    // The control and the reader's place in it stay.
    await expect(page.getByLabel("Look up as")).toHaveValue("custom");
    await expect(field).toBeFocused();
    // The selector itself keeps the focus too, and asks again from there.
    await page.getByLabel("Look up as").focus();
    await page.getByLabel("Look up as").selectOption("desktop");
    await expect(row).toContainText("Found.");
    await expect(page.getByLabel("Look up as")).toBeFocused();
  });
}

test("the answer comes first, in one plain line, before the evidence", async ({ page }) => {
  await mockAdmin(page, "pagespeed_global_admin", { ...globalDetail(F.ALTERNATES_HERO), cache: F.cacheWithLookup(F.LOOKUP_CURRENT) });
  await openConsole(page, "pagespeed_global_admin", DETAIL_HASH);
  await ready(page);
  const verdict = page.getByTestId("url-verdict");
  await expect(verdict).toHaveText(
    "Optimized. Desktop browsers on standard-density screens without data saver that accept WebP get 30.3 KB instead of 44.2 KB, 31.5% smaller. Visual quality 92.5 (good).",
  );
  await expect(verdict).toHaveClass(/health-strip-ok/);
  const top = async (testid: string) => (await page.getByTestId(testid).boundingBox())?.y ?? 0;
  expect(await top("url-verdict")).toBeLessThan(await top("variants-table"));
  expect(await top("url-verdict")).toBeLessThan(await top("url-cache-holds"));
});

test("no record; a URL being optimized says so and when to look again; the banner does not repeat it", async ({ page }) => {
  await mockAdmin(page, "pagespeed_global_admin", { ...globalDetail(F.ALTERNATES_NOT_IN_INDEX), cache: F.cacheWithLookup() });
  await openConsole(page, "pagespeed_global_admin", CSS_HASH);
  await ready(page);
  await expect(page.getByTestId("url-verdict")).toHaveText(/^No record\. /);

  const hero = F.ALTERNATES_HERO.body as { alternates: unknown[] };
  await mockAdmin(
    page,
    "pagespeed_global_admin",
    globalDetail(F.ok({ ...hero, alternates: hero.alternates.slice(0, 1), cooldown: { reason: "processing", remaining_seconds: 125 } })),
  );
  await page.reload();
  await ready(page);
  await expect(page.getByTestId("url-verdict")).toHaveText("Being optimized now. Check again in 2 min.");
  await expect(page.getByTestId("url-detail-status")).toHaveText("Original only");
  await expect(page.getByTestId("url-detail-cooldown")).toHaveCount(0);
  // Work in progress: no list of reasons it might not be optimized.
  await expect(page.getByTestId("url-reasons")).toHaveCount(0);
});

test("a per-host console never asks for the optimizer's record, not even on the first read, and leads with the module's answer", async ({ page }) => {
  const admin = await mockAdmin(page, "pagespeed_admin", { ...F.allReplies(), cache: F.cacheWithLookup() }, { delayMs: { config: 400 } });
  await openConsole(page, "pagespeed_admin", DETAIL_HASH);
  await ready(page);
  await expect(page.getByTestId("url-verdict")).not.toHaveText(/^Unknown\./);
  await page.waitForTimeout(1000);
  expect(admin.calls("v1/daemon/cache/alternates")).toBe(0);
  expect(admin.calls("v1/daemon/cooldowns")).toBe(0);
});

test("another host's URL: the verdict is unknown, and the module is asked once while the page is open", async ({ page }) => {
  // Per host, the record is out of reach first; the reason is that, not the lookup.
  const admin = await mockAdmin(page, "pagespeed_admin", { ...F.allReplies(), cache: F.cacheWithLookup(F.LOOKUP_OTHER_HOST) });
  await openConsole(page, "pagespeed_admin", "#/urls/detail?url=%2Fa.css&host=other.example.test&scheme=https");
  await ready(page);
  await expect(page.getByTestId("url-verdict")).toHaveText("Unknown. The optimizer's record is on the whole-server console.");
  // One lookup, and one read of whether purging is on (for the purge link).
  expect(admin.calls("cache")).toBe(2);
  for (let i = 0; i < 2; i++) {
    const health = admin.calls("v1/daemon/health");
    await page.getByRole("button", { name: "Refresh", exact: true }).click();
    await expect.poll(() => admin.calls("v1/daemon/health")).toBeGreaterThan(health);
  }
  // One lookup, and one read of whether purging is on (for the purge link).
  expect(admin.calls("cache")).toBe(2);
  // An original URL: the module's rows say so; the lookup was asked once and refused.
  await expect(page.getByTestId("url-holds-rewrite-result")).toContainText("Not applicable");
});

test("opened directly, the way back is the page the URL lives under on this console", async ({ page }) => {
  await mockAdmin(page, "pagespeed_global_admin", globalDetail(F.ALTERNATES_HERO));
  await openConsole(page, "pagespeed_global_admin", DETAIL_HASH);
  await ready(page);
  await expect(page.getByTestId("url-back")).toHaveText(/Back to URLs/);
  await expect(page.getByTestId("url-back")).toHaveAttribute("href", "#/urls");

  await mockAdmin(page, "pagespeed_admin", { ...F.allReplies(), cache: F.cacheWithLookup() });
  await openConsole(page, "pagespeed_admin", CSS_HASH);
  await ready(page);
  await expect(page.getByRole("link", { name: "Back to Overview" })).toHaveAttribute("href", "#/overview");
});

test("from a log search, the way back returns to the same search, also after Back from another page", async ({ page }) => {
  await mockAdmin(page, "pagespeed_admin", { ...F.allReplies(), cache: F.cacheWithLookup() });
  const logs = `#/logs?source=module&level=debug&${CSS_LOGS}`;
  await openConsole(page, "pagespeed_admin", logs);
  await expect(page.getByRole("heading", { level: 1, name: "Logs" })).toBeVisible();
  await page.evaluate((hash) => (window.location.hash = hash), CSS_HASH);
  await ready(page);
  await expect(page.getByTestId("url-back")).toHaveText(/Back to Logs/);
  await expect(page.getByTestId("url-back")).toHaveAttribute("href", logs);
  // Away to Overview and Back: the way back is still the search it came from.
  await page.evaluate(() => (window.location.hash = "#/overview"));
  await expect(page.getByRole("heading", { level: 1, name: "Overview" })).toBeVisible();
  await page.goBack();
  await ready(page);
  await expect(page.getByTestId("url-back")).toHaveAttribute("href", logs);
  await page.getByTestId("url-back").click();
  await expect(page.getByRole("heading", { level: 1, name: "Logs" })).toBeVisible();
  expect(new URL(page.url()).hash).toBe(logs);
});

test("a page the HTML cache holds reads \"Stored page.\", with the help for a page that looks wrong", async ({ page }) => {
  const stored = F.ok({ alternates: [{ alternate_id: 1, is_sentinel: false, format: "original", content_type: "html", size: 9000, hit_count: 4 }] });
  await mockAdmin(page, "pagespeed_global_admin", { ...globalDetail(stored), cache: F.cacheWithLookup() });
  await openConsole(page, "pagespeed_global_admin", "#/urls/detail?url=%2F&host=www.example.test&scheme=https");
  await ready(page);
  await expect(page.getByTestId("url-verdict")).toHaveText(/^Stored page\. /);
  await expect(page.getByTestId("url-holds-stored-page")).toContainText("Found.");
  await expect(page.getByTestId("url-page-help")).toBeVisible();
});

test("a page the HTML cache stored as its own two records leads with the stored page, without an empty variants table", async ({ page }) => {
  // The HTML cache's store as the optimizer's index lists it: the page, its headers and its hash.
  const stored = F.ok({
    url: "/calculator/", hostname: "www.example.test", scheme: "https", count: 3,
    alternates: [
      { alternate_id: 60, hit_count: 0, is_sentinel: true, sentinel_name: "content_hash", size: 32 },
      { alternate_id: 12, hit_count: 2, is_sentinel: true, sentinel_name: "original_content", size: 102_400 },
      { alternate_id: 108, hit_count: 1, is_sentinel: true, sentinel_name: "headers_sidecar", size: 110 },
    ],
  });
  await mockAdmin(page, "pagespeed_global_admin", globalDetail(stored));
  await openConsole(page, "pagespeed_global_admin", "#/urls/detail?url=%2Fcalculator%2F&host=www.example.test&scheme=https");
  await ready(page);
  await expect(page.getByTestId("url-verdict")).toHaveText("Stored page. The HTML cache holds this page, 100 KB.");
  await expect(page.getByTestId("url-holds-stored-page")).toHaveText("Stored page Found. The HTML cache holds this page, 100 KB.");
  await expect(page.getByTestId("url-holds-optimized-files")).toHaveText(
    "Optimized files Not applicable: the HTML cache stores a page as this server sent it.",
  );
  // No word that contradicts it: no "Nothing cached", no empty ten-column table.
  await expect(page.getByTestId("url-detail-status")).toHaveCount(0);
  await expect(page.getByTestId("variants-table")).toHaveCount(0);
  await expect(page.locator("main")).not.toContainText(/Nothing cached|Stored, not smaller|Only the original/);
  const records = page.getByTestId("url-internal-records");
  await records.locator("summary").click();
  await expect(records).toContainText("Stored page, as this server sent it");
  await expect(records).toContainText("Stored page's response headers");
  await expect(page.getByTestId("url-page-help")).toBeVisible();
});

test("an address without an extension holding the original alone: where there is an HTML cache, explained without asserting a page", async ({ page }) => {
  const bytesOnly = F.ok({ alternates: [{ alternate_id: 12, hit_count: 0, is_sentinel: true, sentinel_name: "original_content", size: 9000 }] });
  await mockAdmin(page, "pagespeed_global_admin", { ...globalDetail(bytesOnly), stats_json: F.STATS_AGENT_TRAFFIC });
  await openConsole(page, "pagespeed_global_admin", "#/urls/detail?url=%2Fcalculator%2F&host=www.example.test&scheme=https");
  await ready(page);
  await expect(page.getByTestId("url-verdict")).toHaveText(
    "Stored, not smaller. Only the original is stored. If this is an HTML page, the HTML cache does not answer from it: its headers record is missing.",
  );
  await expect(page.getByTestId("url-reasons")).toHaveCount(0);
  await expect(page.getByTestId("url-holds-stored-page")).toContainText("Not found. Only the original is stored. If this is an HTML page");
  await expect(page.getByTestId("url-holds-optimized-files")).toHaveText("Optimized files Not found. Only the original is stored.");
});

test("an address without an extension holding the original alone, on a server without an HTML cache, is a file", async ({ page }) => {
  const bytesOnly = F.ok({ alternates: [{ alternate_id: 12, hit_count: 0, is_sentinel: true, sentinel_name: "original_content", size: 9000 }] });
  await mockAdmin(page, "pagespeed_global_admin", { ...globalDetail(bytesOnly), stats_json: F.STATS_VHOST });
  await openConsole(page, "pagespeed_global_admin", "#/urls/detail?url=%2Fmedia%2F4711&host=www.example.test&scheme=https");
  await ready(page);
  await expect(page.getByTestId("url-verdict")).toHaveText("Stored, not smaller. The optimizer holds no smaller copy of it.");
  await expect(page.locator("main")).not.toContainText(/headers record|HTML cache does not answer/);
  await expect(page.getByTestId("url-holds-stored-page")).toHaveText("Stored page Not found.");
});

test("an optimized file at an address without an extension is a file: its optimized copies, never 'Not applicable'", async ({ page }) => {
  const hero = F.ALTERNATES_HERO.body as Record<string, unknown>;
  await mockAdmin(page, "pagespeed_global_admin", { ...globalDetail(F.ok({ ...hero, url: "/avatar/123" })), stats_json: F.STATS_AGENT_TRAFFIC });
  await openConsole(page, "pagespeed_global_admin", "#/urls/detail?url=%2Favatar%2F123&host=www.example.test&scheme=https");
  await ready(page);
  await expect(page.getByTestId("url-verdict")).toHaveText(/^Optimized\./);
  await expect(page.getByTestId("url-holds-optimized-files")).toContainText("Found. 2 optimized copies (WebP, AVIF).");
  await expect(page.locator("main")).not.toContainText("Not applicable: the HTML cache");
});

test("a partial image says which copy is not stored, without promising it", async ({ page }) => {
  const hero = F.ALTERNATES_HERO.body as { alternates: Array<{ format?: string }> };
  const noAvif = F.ok({ ...hero, alternates: hero.alternates.filter((a) => a.format !== "avif") });
  await mockAdmin(page, "pagespeed_global_admin", globalDetail(noAvif));
  await openConsole(page, "pagespeed_global_admin", DETAIL_HASH);
  await ready(page);
  await expect(page.getByTestId("url-detail-status")).toHaveText("Partial: no AVIF copy");
});

test("the Quality header explains itself to a pointer, a screen reader and a keyboard user", async ({ page }) => {
  await mockAdmin(page, "pagespeed_global_admin", globalDetail(F.ALTERNATES_HERO));
  await openConsole(page, "pagespeed_global_admin", DETAIL_HASH);
  await ready(page);
  const said = "Visual quality score (SSIMULACRA2), 0 to 100. 70 and up is good.";
  await expect(page.getByRole("columnheader", { name: "Quality" })).toHaveAttribute("title", said);
  await expect(page.getByRole("button", { name: "Quality" })).toHaveAccessibleDescription(said);
  await expect(page.getByTestId("url-quality-note")).toHaveText(`Quality: ${said}`);
});

test("in forced colours the lookup's selector and the page help keep their edges", async ({ page }) => {
  await page.emulateMedia({ forcedColors: "active" });
  await mockAdmin(page, "pagespeed_global_admin", { ...globalDetail(F.ALTERNATES_HERO), cache: F.cacheWithLookup(F.LOOKUP_OPTIMIZED) });
  await openConsole(page, "pagespeed_global_admin", REWRITTEN_HASH);
  await ready(page);
  const edge = (locator: ReturnType<typeof page.getByTestId>) =>
    locator.evaluate((el) => {
      const cs = getComputedStyle(el);
      return cs.borderTopStyle !== "none" && parseFloat(cs.borderTopWidth) > 0;
    });
  expect(await edge(page.getByLabel("Look up as"))).toBe(true);
  await mockAdmin(page, "pagespeed_global_admin", { ...globalDetail(F.ALTERNATES_NOT_IN_INDEX), cache: F.cacheWithLookup() });
  await openConsole(page, "pagespeed_global_admin", "#/urls/detail?url=%2Fblog%2Fpost&host=www.example.test&scheme=https");
  await ready(page);
  expect(await edge(page.getByTestId("url-page-help"))).toBe(true);
});

test("Copy this answer hands over the verdict, the sizes and what the cache holds", async ({ page }) => {
  await page.addInitScript(() => {
    Object.defineProperty(navigator, "clipboard", {
      configurable: true,
      value: { writeText: async (text: string) => void ((window as unknown as { __copied: string }).__copied = text) },
    });
  });
  await mockAdmin(page, "pagespeed_global_admin", globalDetail(F.ALTERNATES_HERO));
  await openConsole(page, "pagespeed_global_admin", DETAIL_HASH);
  await ready(page);
  await page.getByRole("button", { name: "Copy this answer" }).click();
  await expect(page.getByTestId("url-copy-answer-status")).toHaveText("Copied");
  const text = (await page.evaluate(() => (window as unknown as { __copied?: string }).__copied)) ?? "";
  const lines = text.split("\n");
  expect(lines[0]).toBe("URL: https://www.example.test/hero.png");
  expect(lines[1]).toBe(await page.getByTestId("url-verdict").textContent());
  expect(lines[2]).toBe(await page.getByTestId("url-client-gets").textContent());
  expect(text).toContain("What the cache holds:\n  Stored page: ");
  expect(text).toMatch(/\nConsole: \S+\nTime: /);
});

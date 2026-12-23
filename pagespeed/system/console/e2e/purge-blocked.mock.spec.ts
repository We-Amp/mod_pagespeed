// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.

// The Purge view where purges are blocked, on a public console, and the flush
// file it names instead. Self-contained (support/mock-admin.ts); run after build.sh.

import AxeBuilder from "@axe-core/playwright";
import { expect, test, type Page } from "@playwright/test";
import * as F from "./support/fixtures";
import { mockAdmin, openConsole, type Admin, type Reply } from "./support/mock-admin";

test.use({ locale: "en-US", timezoneId: "UTC" });

const cache = (fields: Record<string, unknown>): Reply => F.ok({ ...(F.CACHE_STRUCTURE_PURGE_ON.body as object), ...fields });
const PUBLIC_TEXT = "Options\n  PublicAdminAccess (paa)              true\n";
const publicConfig = (of: Reply, extra: Record<string, unknown> = {}): Reply =>
  F.ok({ ...(of.body as object), config: PUBLIC_TEXT, effective_config: PUBLIC_TEXT, ...extra });

const FLUSH_ON = "To empty the entire cache, touch cache.flush in the FileCachePath directory on the server.";
const FLUSH_OFF =
  "Touching cache.flush does not empty the cache here: CacheFlushFilename names that file, so purges are recorded in it. " +
  "Remove the CacheFlushFilename line to turn it on.";

async function open(page: Page, listing: Reply, config: Reply = F.CONFIG_GLOBAL, admin: Admin = "pagespeed_global_admin") {
  await mockAdmin(page, admin, { ...F.allReplies(), config, cache: listing });
  await openConsole(page, admin, "#/caches?view=purge");
  await expect(page.getByTestId("purge-checking")).toHaveCount(0);
  await expect(page.getByTestId("purge-state")).toBeVisible();
}

async function expectNoControls(page: Page) {
  await expect(page.getByRole("button", { name: "Purge URL" })).toHaveCount(0);
  await expect(page.getByRole("button", { name: "Purge entire cache" })).toHaveCount(0);
  await expect(page.getByLabel("URL to purge", { exact: true })).toHaveCount(0);
}

async function expectAccessible(page: Page) {
  const { violations } = await new AxeBuilder({ page }).analyze();
  expect(violations.map((v) => `${v.id}: ${v.nodes.map((n) => n.target.join(" ")).join(" | ")}`)).toEqual([]);
}

test("blocked by BlockPurges: no control that would fail, the reason and the flush file instead", async ({ page }) => {
  await open(page, cache({ purge_blocked: "console", purge_all_blocked: "whole", flush_file: true }));
  await expect(page.getByTestId("purge-state")).toHaveText("Purges blocked");
  await expect(page.getByTestId("purge-blocked-note").locator("p").first()).toHaveText("Purges are blocked by BlockPurges.");
  await expect(page.getByTestId("purge-flush-file")).toHaveText(FLUSH_ON);
  await expectNoControls(page);
  await expect(page.getByTestId("purge-command")).toHaveCount(0);
  await expect(page.getByTestId("purged-urls")).toBeVisible();
  await expectAccessible(page);
});

test("blocked on a host's console: the same", async ({ page }) => {
  await open(page, cache({ purge_blocked: "console", flush_file: true }), F.CONFIG_VHOST, "pagespeed_admin");
  await expect(page.getByTestId("purge-blocked-note")).toContainText("Purges are blocked by BlockPurges.");
  await expect(page.getByTestId("purge-flush-file")).toHaveText(FLUSH_ON);
  await expectNoControls(page);
});

test("the flush file is off: it says why and how to turn it on", async ({ page }) => {
  await open(page, cache({ purge_blocked: "console", purge_all_blocked: "console", flush_file: false }));
  await expect(page.getByTestId("purge-flush-file")).toHaveText(FLUSH_OFF);
});

test("only the entire cache is blocked: a URL can be purged, one ending in * is not sent", async ({ page }) => {
  await open(page, cache({ purge_all_blocked: "whole", flush_file: true }));
  const purged: string[] = [];
  await page.route(/\/cache\?purge=/, (route) => {
    purged.push(route.request().url());
    return route.fulfill({ status: 200, contentType: "application/json", body: JSON.stringify({ success: true, rewrite: "cleared", optimizer_cache: "cleared" }) });
  });
  await expect(page.getByTestId("purge-state")).toHaveText("Purging on");
  const all = page.getByTestId("purge-all");
  await expect(all).toContainText("Purging the entire cache is blocked by BlockPurges.");
  await expect(all.getByTestId("purge-flush-file")).toHaveText(FLUSH_ON);
  await expect(page.getByRole("button", { name: "Purge entire cache" })).toHaveCount(0);
  await expect(page.getByTestId("purge-url-hint")).toHaveText("One full URL, with http or https, as visitors request it.");
  await expect(page.getByTestId("purge-reach")).not.toContainText("ending in *");
  const field = page.getByLabel("URL to purge", { exact: true });
  await field.fill("https://example.test/*");
  await page.getByRole("button", { name: "Purge URL" }).click();
  await expect(page.getByTestId("purge-result")).toHaveText("Not purged: purging the entire cache is blocked by BlockPurges.");
  expect(purged).toEqual([]);
  await field.fill("https://example.test/a.css");
  await page.getByRole("button", { name: "Purge URL" }).click();
  await expect(page.getByTestId("purge-result")).toHaveText(/^Purged https:\/\/example\.test\/a\.css/);
  expect(purged).toHaveLength(1);
  await expectAccessible(page);
});

test("a public console, asked from elsewhere: it purges only on the server, and shows the commands", async ({ page }) => {
  await open(
    page,
    cache({ purge_blocked: "public_console", purge_all_blocked: "public_console", flush_file: true }),
    publicConfig(F.CONFIG_GLOBAL),
  );
  await expect(page.getByTestId("purge-state")).toHaveText("Purging on the server only");
  await expect(page.getByTestId("purge-on-server")).toContainText(
    "This console is public (PublicAdminAccess on), so it purges only for requests made on the server itself.",
  );
  await expect(page.getByTestId("purge-command")).toHaveText(
    'curl -G -X POST -H "Content-Length: 0" -H "X-Requested-With: XMLHttpRequest" --connect-to "::127.0.0.1:" ' +
      '--data-urlencode "purge=http://console.test/page" "http://console.test/pagespeed_global_admin/cache"',
  );
  await expect(page.getByTestId("purge-all-command")).toContainText('"purge=*"');
  await expect(page.getByTestId("purge-flush-file")).toHaveText(FLUSH_ON);
  await expectNoControls(page);
  await expectAccessible(page);
});

test("a public console that would accept this reader's purge offers no control either", async ({ page }) => {
  await open(page, cache({ flush_file: true }), publicConfig(F.CONFIG_VHOST, { server_type: "iis" }), "pagespeed_admin");
  await expect(page.getByTestId("purge-on-server")).toContainText(
    "This console is public (PublicAdminAccess on), so it does not offer purging on this page.",
  );
  await expect(page.getByTestId("purge-command")).toHaveText(/^curl\.exe .*"http:\/\/console\.test\/pagespeed_admin\/cache"$/);
  await expect(page.getByTestId("purge-all")).toHaveCount(0);
  await expectNoControls(page);
});

test("a slow configuration: no purge control is drawn before the console is known to be public", async ({ page }) => {
  await mockAdmin(
    page,
    "pagespeed_global_admin",
    { ...F.allReplies(), config: publicConfig(F.CONFIG_GLOBAL), cache: cache({}) },
    { delayMs: { config: 1200 } },
  );
  await openConsole(page, "pagespeed_global_admin", "#/caches?view=purge");
  await expect(page.getByTestId("purge-checking")).toBeVisible();
  await expect(page.getByTestId("purge-checking").or(page.getByRole("button", { name: "Purge URL" })).or(page.getByTestId("purge-command"))).toHaveAttribute(
    "data-testid",
    "purge-checking",
  );
  await page.waitForTimeout(600);
  await expectNoControls(page);
  await expect(page.getByTestId("purge-command")).toBeVisible();
  await expectNoControls(page);
});

test("purging off: the flush file is named, by the file the configuration names if it does", async ({ page }) => {
  await open(page, cache({ purge_enabled: false, flush_file: true }));
  await expect(page.getByTestId("purge-disabled-note").getByTestId("purge-flush-file")).toHaveText(FLUSH_ON);

  const text = "Options\n  CacheFlushFilename (acff)            my.flush\n";
  await open(page, cache({ purge_enabled: false, flush_file: true }), F.ok({ ...(F.CONFIG_GLOBAL.body as object), config: text, effective_config: text }));
  await page.reload();
  await expect(page.getByTestId("purge-flush-file")).toHaveText(
    "To empty the entire cache, touch the file that CacheFlushFilename names on the server.",
  );
});

test("an older module says nothing of blocks or the flush file: the controls as before", async ({ page }) => {
  await open(page, F.CACHE_STRUCTURE_PURGE_ON);
  await expect(page.getByRole("button", { name: "Purge URL" })).toBeVisible();
  await expect(page.getByRole("button", { name: "Purge entire cache" })).toBeVisible();
  await expect(page.getByTestId("purge-flush-file")).toHaveCount(0);
});

for (const [kind, sentence] of [
  ["console", "Not purged: purges are blocked by BlockPurges."],
  ["public_console", "Not purged: a public console purges only for requests made on the server itself."],
] as const) {
  test(`a purge refused with 403 (${kind}) reads as a sentence`, async ({ page }) => {
    await open(page, F.CACHE_STRUCTURE_PURGE_ON);
    await page.route(/\/cache\?purge=/, (route) =>
      route.fulfill({
        status: 403,
        contentType: "application/json",
        body: JSON.stringify({ success: false, error: "purge_blocked", kind, setting: "BlockPurges" }),
      }),
    );
    await page.getByLabel("URL to purge", { exact: true }).fill("https://example.test/a.css");
    await page.getByRole("button", { name: "Purge URL" }).click();
    await expect(page.getByTestId("purge-result")).toHaveText(sentence);
    await expect(page.getByTestId("purge-result")).toHaveAttribute("role", "alert");
    await expect(page.getByTestId("purge-error")).toHaveCount(0);
    await expect(page.getByTestId("cache-purge")).not.toContainText("purge_blocked");
  });
}

test("the commands fit a phone", async ({ page }) => {
  await page.setViewportSize({ width: 360, height: 800 });
  await open(page, cache({ purge_blocked: "public_console", purge_all_blocked: "public_console" }), publicConfig(F.CONFIG_GLOBAL));
  await expect(page.getByTestId("purge-command")).toBeVisible();
  expect(await page.evaluate(() => document.documentElement.scrollWidth - document.documentElement.clientWidth)).toBeLessThanOrEqual(0);
});

test.describe("URL detail: Purge this URL", () => {
  const HASH = "#/urls/detail?url=%2Fa.css&host=www.example.test&scheme=https";
  const cases: ReadonlyArray<readonly [string, Reply, Reply, number]> = [
    ["not blocked", cache({}), F.CONFIG_VHOST, 1],
    ["blocked by BlockPurges", cache({ purge_blocked: "console" }), F.CONFIG_VHOST, 0],
    ["a public console", cache({ purge_blocked: "public_console" }), publicConfig(F.CONFIG_VHOST), 0],
    ["a public console that would accept it", cache({}), publicConfig(F.CONFIG_VHOST), 0],
  ];
  for (const [name, listing, config, links] of cases) {
    test(name, async ({ page }) => {
      const admin = await mockAdmin(page, "pagespeed_admin", { ...F.allReplies(), config, cache: F.cacheWithLookup(undefined, listing) });
      await openConsole(page, "pagespeed_admin", HASH);
      await expect(page.getByTestId("url-module-log")).toBeVisible();
      await expect.poll(() => admin.calls("cache")).toBeGreaterThanOrEqual(2);
      await page.waitForTimeout(200);
      await expect(page.getByTestId("url-purge-link")).toHaveCount(links);
    });
  }
});

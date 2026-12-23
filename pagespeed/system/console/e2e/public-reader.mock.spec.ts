// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.

// A public console, read from outside: what is hidden says why, and how to
// see it. Self-contained (support/mock-admin.ts); run after build.sh.

import { expect, test } from "@playwright/test";
import * as F from "./support/fixtures";
import * as RP from "./support/rule-packs-fixtures";
import { mockAdmin, openConsole } from "./support/mock-admin";

test.use({ locale: "en-US", timezoneId: "UTC" });

const WHY = "because this console is public (PublicAdminAccess on)";
const HOW = "open the console from the server itself, for example through an SSH tunnel, or turn PublicAdminAccess off.";
const HIDDEN = { status: 403, body: { error: "hidden_from_public_reader" } };
const entry = { hostname: "www.example.test", scheme: "https", alternate_count: 1 };
const replies = {
  ...F.allReplies(),
  config: F.CONFIG_GLOBAL,
  "v1/daemon/cache/urls": {
    status: 200,
    body: {
      urls: [
        { ...entry, url: "/page?id=***", query_masked: true },
        { ...entry, url: "/page?id=***", query_masked: true },
        { ...entry, url: "/hero.png" },
      ],
      total: 3,
      has_more: false,
      query_values_hidden: true,
    },
  },
  "v1/daemon/cache/alternates": HIDDEN,
  "v1/daemon/logs": HIDDEN,
};

test("the URL list says why query values are hidden, and links only what can be opened", async ({ page }) => {
  await mockAdmin(page, "pagespeed_global_admin", replies);
  await openConsole(page, "pagespeed_global_admin", "#/urls");
  await expect(page.getByTestId("urls-query-hidden")).toContainText(WHY);
  await expect(page.getByTestId("urls-query-hidden")).toContainText(HOW);
  const table = page.getByTestId("urls-table");
  await expect(table.getByText("(query hidden)")).toHaveCount(2);
  await expect(table.locator("tbody a")).toHaveCount(1);
});

test("the log says why it is hidden", async ({ page }) => {
  await mockAdmin(page, "pagespeed_global_admin", replies);
  await openConsole(page, "pagespeed_global_admin", "#/logs");
  await expect(page.getByTestId("logs-optimizer-hidden")).toContainText(WHY);
  await expect(page.getByTestId("logs-optimizer-hidden")).toContainText(HOW);
});

test("the page of a URL with a query says why the optimizer's record is hidden", async ({ page }) => {
  await mockAdmin(page, "pagespeed_global_admin", replies);
  await openConsole(page, "pagespeed_global_admin", "#/urls/detail?url=%2Fpage%3Fid%3D42&host=www.example.test&scheme=https");
  await expect(page.getByTestId("url-detail-hidden")).toContainText(WHY);
  await expect(page.getByTestId("url-detail-hidden")).toContainText(HOW);
  await expect(page.getByTestId("url-optimizer-log")).toHaveCount(0);
});

test("the module's own pages say why query values are hidden", async ({ page }) => {
  const marked = (reply: { body: unknown }, more = {}) => ({ status: 200, body: { ...(reply.body as object), query_values_hidden: true, ...more } });
  await mockAdmin(page, "pagespeed_global_admin", {
    ...replies,
    message_history: marked(F.MESSAGES, {
      messages: [{ severity: "error", message: "[Mon, 01 Jan 2024 00:00:00 GMT] Fetch of https://www.example.test/a?id=*** failed" }],
    }),
    rule_packs: marked(RP.GLOBAL_TWO),
    cache: F.CACHE_STRUCTURE_PURGE_ON,
    config: marked(F.CONFIG_GLOBAL, {
      config: "Version: 1: on\n\nOptions\n  RemoteConfigurationUrl (rcu)  https://www.example.test/c?token=***\n",
    }),
  });
  await page.route(/\/cache\?purge_set/, (route) =>
    route.fulfill({
      status: 200,
      contentType: "application/json",
      body: JSON.stringify({
        purge_set: "Global@Thu, 01 Jan 1970 00:00:00 GMT\nhttps://www.example.test/a?id=***@Mon, 01 Jan 2024 00:00:00 GMT",
        query_values_hidden: true,
      }),
    }),
  );
  await openConsole(page, "pagespeed_global_admin", "#/logs");
  await expect(page.getByTestId("logs-query-hidden")).toContainText(WHY);
  await expect(page.getByTestId("logs-timeline")).toContainText("/a?id=***");
  await expect(page.getByTestId("log-inspect")).toHaveCount(0);
  await openConsole(page, "pagespeed_global_admin", "#/configuration");
  await expect(page.getByTestId("config-query-hidden")).toContainText(HOW);
  await openConsole(page, "pagespeed_global_admin", "#/rule-packs");
  await expect(page.getByTestId("rp-query-hidden")).toContainText(HOW);
  await openConsole(page, "pagespeed_global_admin", "#/caches?view=purge");
  await expect(page.getByTestId("purged-query-hidden")).toContainText(HOW);
  await expect(page.getByTestId("purged-table")).toContainText("/a?id=***");
});

// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.

// The console in a browser whose language is not a valid language tag
// (Chromium in a container without a language set reports "en-US@posix").
// Self-contained (support/mock-admin.ts); run after build.sh.

import { expect, test } from "@playwright/test";
import * as F from "./support/fixtures";
import { mockAdmin, openConsole } from "./support/mock-admin";
import { rigWholeServerReplies } from "./support/rig";

const PAGES = [
  "overview", "showcase", "savings", "graphs", "caches", "html-cache", "logs", "optimizer", "statistics",
  "histograms", "configuration", "urls", "urls/detail?url=%2Fhero.png&host=www.example.test&scheme=https", "rule-packs", "about", "support",
];

test("every page loads in a browser that reports an invalid language", async ({ page }) => {
  await page.addInitScript(() => {
    Object.defineProperty(Navigator.prototype, "language", { get: () => "en-US@posix", configurable: true });
    Object.defineProperty(Navigator.prototype, "languages", { get: () => ["en-US@posix"], configurable: true });
  });
  const errors: string[] = [];
  page.on("pageerror", (e) => errors.push(e.message));
  await mockAdmin(page, "pagespeed_global_admin", { ...rigWholeServerReplies(), "v1/daemon/cache/alternates": F.ALTERNATES_NOT_IN_INDEX });
  for (const hash of PAGES) {
    await openConsole(page, "pagespeed_global_admin", `#/${hash}`);
    // A new document for each page: the failure is in the code's first run.
    await page.reload();
    await expect(page.getByRole("heading", { level: 1 }), hash).toBeVisible();
    await expect(page.getByText("Could not load this page"), hash).toHaveCount(0);
  }
  // The charts are drawn, by the library that read the language.
  await openConsole(page, "pagespeed_global_admin", "#/graphs");
  await expect(page.locator(".uplot canvas").first()).toBeVisible();
  expect(errors).toEqual([]);
});

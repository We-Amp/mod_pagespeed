// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.

// The finding about the optimizer's cache against a real server: absent
// while the web server uses it, there while it cannot, gone after recovery.
// The nightly runs this three times and changes the cache in between
// (CONSOLE_LIVE_VOLUME: "missing" after it took the volume file away and
// restarted the server, "back" after it put the file back). Without the
// variable the server is expected to be healthy.

import { test, expect, type Page } from "@playwright/test";
import { LIVE_BASE } from "./support/live";

const STATE = process.env.CONSOLE_LIVE_VOLUME ?? "";
/** A stylesheet of a site that uses the optimizer; its requests keep the state current. */
const PROBE = process.env.CONSOLE_LIVE_OPTIMIZER_URL ?? "";

async function gauges(page: Page): Promise<Record<string, number>> {
  const reply = await page.request.get(`${LIVE_BASE}stats_json`);
  expect(reply.ok()).toBe(true);
  return ((await reply.json()) as { variables: Record<string, number> }).variables;
}

test.describe("The optimizer's cache", () => {
  test.skip(PROBE === "", "CONSOLE_LIVE_OPTIMIZER_URL names no site that uses the optimizer");
  // Longer than the 2 minutes a failure may last before it is a finding.
  test.setTimeout(300_000);

  test(`finding with the cache ${STATE || "in use"}`, async ({ page }) => {
    const finding = page.getByTestId("alert-volume-not-opened");
    const probe = async () => expect((await page.request.get(PROBE)).status()).toBe(200);
    await page.goto(`${LIVE_BASE}#/overview`);
    await expect(page.getByTestId("module-card")).toBeVisible({ timeout: 10_000 });

    if (STATE === "missing") {
      await expect(async () => {
        await probe();
        await expect(finding).toBeVisible({ timeout: 1000 });
      }).toPass({ timeout: 240_000, intervals: [2000] });
      await expect(finding).toContainText("At least one web server process has not been able to use the optimizer's cache since 2");
      await expect(finding).toContainText("Pages are served normally");
      await expect(finding.getByTestId("finding-fix")).toContainText("Restart the optimizer");
      return;
    }

    // Every process has the cache open: it was reported, and nothing fails.
    await expect(async () => {
      await probe();
      const v = await gauges(page);
      expect(v.optimizer_volume_attached_ms).toBeGreaterThan(0);
      expect(v.optimizer_volume_failing_since_ms).toBe(0);
    }).toPass({ timeout: 240_000, intervals: [1000] });
    await page.reload();
    await expect(page.getByTestId("module-card")).toBeVisible({ timeout: 10_000 });
    await expect(page.getByTestId("findings-summary")).toBeVisible({ timeout: 10_000 });
    await expect(finding).toHaveCount(0);
  });
});

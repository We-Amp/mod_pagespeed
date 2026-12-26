// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.

// Signed agents by signer (the module's web_bot_auth_signers page): the card
// on the HTML cache page and the link from Overview's AI agent traffic.
// Self-contained (support/mock-admin.ts); run after build.sh.

import { expect, test, type Page } from "@playwright/test";
import * as F from "./support/fixtures";
import { mockAdmin, openConsole, type Leaf, type Responder } from "./support/mock-admin";

test.use({ locale: "en-US", timezoneId: "UTC" });

const PUBLIC_CONFIG = "Options\n  PublicAdminAccess (paa)   on\n";

async function openHtmlCache(page: Page, replies: Partial<Record<Leaf, Responder>>, admin: "pagespeed_admin" | "pagespeed_global_admin" = "pagespeed_admin") {
  const mock = await mockAdmin(page, admin, { ...F.allReplies(), ...replies });
  await openConsole(page, admin, "#/html-cache");
  await expect(page.getByRole("heading", { level: 1, name: "HTML cache (experimental)" })).toBeVisible();
  await expect(page.locator("main .loading")).toHaveCount(0);
  return mock;
}

test("a public console: signer names with ranges, labelled approximate, no keys and no claimed hosts", async ({ page }) => {
  await openHtmlCache(page, {
    config: { status: 200, body: { config: PUBLIC_CONFIG, effective_config: PUBLIC_CONFIG, scope: "vhost", host: "www.example.test:80" } },
    web_bot_auth_signers: {
      status: 200,
      body: {
        counting: true,
        exact: false,
        scope: "server",
        verified_total: "100-999",
        signers: [
          { signer: "agent-b.example", directory: "agent-b.example", count: "1-99" },
          { signer: "agent-c.example", directory: "agent-c.example", count: "100-999" },
        ],
        other_verified: "1-99",
        unknown_signer_total: "0",
      },
    },
  });
  const card = page.getByTestId("signed-agents");
  await expect(card.getByRole("heading", { name: /Signed agents/ })).toBeVisible();
  // A per-host console: coarse counts, and the counts are the whole server's.
  await expect(card.getByTestId("signed-agents-precision")).toHaveText("Approximate (per-host console)");
  await expect(card.getByTestId("signed-agents-lead")).toHaveText(
    "Requests whose Web Bot Auth signature verified, by the signer whose key verified it. Counted over time; kept across web server restarts. Counts are for the whole server.",
  );
  const rows = card.getByTestId("signed-agents-row");
  await expect(rows).toHaveCount(2);
  // Each signer is named by its directory: no column repeats it.
  await expect(card.getByRole("columnheader", { name: "Key directory" })).toHaveCount(0);
  await expect(rows.nth(0)).toContainText("agent-c.example");
  await expect(rows.nth(0)).toContainText("100–999");
  await expect(rows.nth(1)).toContainText("1–99");
  await expect(card.getByTestId("signed-agents-other")).toContainText("Other signers");
  await expect(card.getByTestId("signed-agents-total")).toContainText("100–999");
  await expect(card.getByTestId("signed-agents-claimed")).toHaveCount(0);
  await expect(card.getByTestId("signed-agents-unknown")).toHaveCount(0);
  await expect(card.getByTestId("signed-agents-approximate")).toBeVisible();
  // It points to a restricted console, not to "the whole-server console" a public whole-server console already is.
  await expect(card.getByTestId("signed-agents-approximate")).toContainText("exact counts and keys show on a console where admin access is restricted.");
});

test("a restricted whole-server console: exact counts, keys, and unknown signers by claimed host", async ({ page }) => {
  await openHtmlCache(
    page,
    {
      config: F.CONFIG_GLOBAL,
      stats_json: F.STATS_GLOBAL,
      web_bot_auth_signers: {
        status: 200,
        body: {
          counting: true,
          exact: true,
          scope: "server",
          since: "2026-12-01",
          verified_total: 32,
          signers: [
            { signer: "agent-a.example", directory: "agent-a.example", key: "kid-a", count: 4 },
            { signer: "agent-c.example", directory: "agent-c.example", key: "kid-c", count: 19 },
            { signer: "agent-b.example", directory: "agent-b.example", key: "kid-b", count: 9 },
          ],
          other_verified: 0,
          unknown_signer_total: 3,
          unknown_signers: [{ claimed_host: "bot.example", count: 2 }],
          unknown_signer_other_hosts: 0,
          unknown_signer_no_claimed_host: 1,
        },
      },
    },
    "pagespeed_global_admin",
  );
  const card = page.getByTestId("signed-agents");
  await expect(card.getByTestId("signed-agents-precision")).toHaveText("Exact");
  // The module's start day for the counter file; the whole-server console needs no scope note.
  await expect(card.getByTestId("signed-agents-lead")).toHaveText(
    "Requests whose Web Bot Auth signature verified, by the signer whose key verified it. Counted since 2026-12-01, across web server restarts.",
  );
  const rows = card.getByTestId("signed-agents-row");
  await expect(rows).toHaveCount(3);
  await expect(rows.nth(0)).toContainText("agent-c.example");
  await expect(rows.nth(0)).toContainText("kid-c");
  await expect(rows.nth(0).locator("td.num")).toHaveText("19");
  await expect(card.getByTestId("signed-agents-total").locator("td.num")).toHaveText("32");
  await expect(card.getByTestId("signed-agents-unknown")).toHaveText("Signed with a key no configured key source holds: 3");
  const claimed = card.getByTestId("signed-agents-claimed");
  await expect(claimed.getByTestId("signed-agents-claimed-row")).toHaveText(["bot.example2"]);
  await expect(claimed).toContainText("No host claimed");
  await expect(card.getByTestId("signed-agents-approximate")).toHaveCount(0);
});

test("counting, nothing counted yet: one quiet line", async ({ page }) => {
  await openHtmlCache(page, {
    web_bot_auth_signers: {
      status: 200,
      body: { counting: true, exact: false, scope: "server", verified_total: "0", signers: [], other_verified: "0", unknown_signer_total: "0" },
    },
  });
  const card = page.getByTestId("signed-agents");
  await expect(card.getByTestId("signed-agents-empty")).toHaveText("No signed request has been counted yet.");
  await expect(card.getByTestId("signed-agents-table")).toHaveCount(0);
});

test("not counting: a quiet note and no figures", async ({ page }) => {
  await openHtmlCache(page, {
    web_bot_auth_signers: { status: 200, body: { counting: false, exact: false, scope: "server" } },
  });
  const card = page.getByTestId("signed-agents");
  await expect(card.getByTestId("signed-agents-off")).toHaveText("Signers are not counted on this server.");
  await expect(card.getByTestId("signed-agents-precision")).toHaveCount(0);
  await expect(card.getByTestId("signed-agents-table")).toHaveCount(0);
});

test("a module without the page: no card, and it is not asked again", async ({ page }) => {
  await page.clock.install();
  const mock = await openHtmlCache(page, {});
  await expect(page.getByTestId("signed-agents")).toHaveCount(0);
  const reads = mock.calls("web_bot_auth_signers");
  expect(reads).toBe(1);
  await page.clock.runFor(45_000);
  await expect.poll(() => mock.calls("stats_json")).toBeGreaterThan(2);
  expect(mock.calls("web_bot_auth_signers")).toBe(1);
});

test("hostile names, directories, keys and hosts are shown as text, never as markup", async ({ page }) => {
  const hostile = `<img src=x onerror="window.__pwned=1">&amp; 'q'`;
  await openHtmlCache(
    page,
    {
      config: F.CONFIG_GLOBAL,
      stats_json: F.STATS_GLOBAL,
      web_bot_auth_signers: {
        status: 200,
        body: {
          counting: true,
          exact: true,
          verified_total: 2,
          signers: [{ signer: hostile, name: hostile, directory: `${hostile}.example`, key: `<b>${hostile}</b>`, count: 2 }],
          other_verified: 0,
          unknown_signer_total: 1,
          unknown_signers: [{ claimed_host: `<script>window.__pwned=2</script>`, count: 1 }],
          unknown_signer_other_hosts: 0,
          unknown_signer_no_claimed_host: 0,
        },
      },
    },
    "pagespeed_global_admin",
  );
  const card = page.getByTestId("signed-agents");
  const row = card.getByTestId("signed-agents-row");
  await expect(row.locator("th")).toContainText(hostile);
  await expect(row.locator("code")).toHaveText(`<b>${hostile}</b>`);
  await expect(row.locator("td").first()).toHaveText(`${hostile}.example`);
  await expect(card.getByTestId("signed-agents-claimed-row").locator("th")).toHaveText("<script>window.__pwned=2</script>");
  await expect(card.locator("img, b, script")).toHaveCount(0);
  expect(await page.evaluate(() => (window as unknown as { __pwned?: number }).__pwned)).toBeUndefined();
});

test("Overview links its signed-agent row to the signer breakdown", async ({ page }) => {
  const stats = F.STATS_VHOST.body as { variables: Record<string, number> };
  await mockAdmin(page, "pagespeed_admin", {
    ...F.allReplies(),
    stats_json: {
      status: 200,
      body: { ...stats, variables: { ...stats.variables, daemon_html_agent_class_c1: 5, daemon_html_agent_class_c3: 10, daemon_html_agent_class_c4: 85 } },
    },
  });
  await openConsole(page, "pagespeed_admin", "#/overview");
  const link = page.getByTestId("agent-traffic-signers").getByRole("link", { name: "Signed agents by signer" });
  await expect(link).toBeVisible();
  await link.click();
  await expect(page).toHaveURL(/#\/html-cache$/);
});

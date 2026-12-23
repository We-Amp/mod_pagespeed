// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.

// The Rule packs page over the module's JSON status, every state mocked end
// to end: zero, one and two packs, a pack not read yet (polled again), a
// refused pack, a duplicate id, overlap warnings, the decision tail's
// filters and its pack selector, and the host lens. Self-contained
// (support/mock-admin.ts); run after build.sh.

import { expect, test, type Page } from "@playwright/test";
import * as F from "./support/fixtures";
import * as R from "./support/rule-packs-fixtures";
import { ORIGIN, mockAdmin, openConsole, type Responder } from "./support/mock-admin";

test.use({ locale: "en-US", timezoneId: "UTC" });

const replies = (rule_packs: Responder, config = F.CONFIG_VHOST) => ({ ...F.allReplies(), config, rule_packs });

async function ready(page: Page) {
  await expect(page.getByRole("heading", { level: 1, name: "Rule packs" })).toBeVisible();
  await expect(page.locator("main .loading")).toHaveCount(0);
}

test.describe("the packs", () => {
  test("no pack file configured says so plainly", async ({ page }) => {
    await mockAdmin(page, "pagespeed_admin", replies(R.ZERO));
    await openConsole(page, "pagespeed_admin", "#/rule-packs");
    await ready(page);
    await expect(page.getByTestId("rp-none-configured")).toContainText("No rule pack is configured");
    await expect(page.getByTestId("rp-filter-enabled")).toHaveText("off");
    await expect(page.getByTestId("rp-pack")).toHaveCount(0);
    await expect(page.getByTestId("rp-not-loaded-yet")).toHaveCount(0);
    await expect(page.getByTestId("rp-counters")).toContainText("reports no rule pack counters");
  });

  test("one pack: configuration first, then the pack, the counters and the decisions", async ({ page }) => {
    await mockAdmin(page, "pagespeed_admin", replies(R.ONE));
    await openConsole(page, "pagespeed_admin", "#/rule-packs");
    await ready(page);
    const headings = await page.locator("main h2").allTextContents();
    expect(headings).toEqual(["Configuration", "Packs", "Counters", "Decisions"]);
    await expect(page.getByTestId("rp-filter-enabled")).toHaveText("on");
    await expect(page.getByTestId("rp-mode")).toHaveText("report");
    await expect(page.getByTestId("rp-files")).toContainText("/etc/packs/edge.json");
    const pack = page.getByTestId("rp-pack");
    await expect(pack).toHaveCount(1);
    await expect(pack).toContainText("edge-seo");
    await expect(pack).toContainText("0.1.0");
    await expect(pack).toContainText("Example Publisher");
    await expect(pack).toContainText("not verified");
    await expect(pack.locator(".state-badge")).toHaveText("loaded");
    await expect(page.getByTestId("rp-counter")).toHaveCount(3);
    await expect(page.getByTestId("rp-counter").first()).toContainText("actions_applied");
    await expect(page.getByTestId("rp-decision")).toHaveCount(3);
    // The log's day is a UTC day; its times are shown in the reader's zone, and the lead says both.
    await expect(page.getByTestId("rp-tail-lead")).toContainText(
      "The latest decisions in the log of 2026-10-11 (a day in UTC; times below in your time zone), newest first",
    );
    // Newest first, as the module sends them; a hostile path stays text.
    await expect(page.getByTestId("rp-decision").first()).toContainText("/<script>alert(1)</script>");
    await expect(page.locator("main script")).toHaveCount(0);
    await expect(page.getByTestId("rp-decision").last()).toContainText("missing by edge-seo");
  });

  test("asks for the server's largest tail", async ({ page }) => {
    const seen: string[] = [];
    await mockAdmin(page, "pagespeed_admin", replies((_c, req) => (seen.push(req.url.search), R.ONE)));
    await openConsole(page, "pagespeed_admin", "#/rule-packs");
    await ready(page);
    expect(seen[0]).toContain("limit=1000");
    expect(seen[0]).toContain("json=1");
  });

  test("two packs in load order, with a refused file, a duplicate id, a licence and overlap warnings", async ({ page }) => {
    await mockAdmin(page, "pagespeed_admin", replies(R.TWO_BY_PACK));
    await openConsole(page, "pagespeed_admin", "#/rule-packs");
    await ready(page);
    const packs = page.getByTestId("rp-pack");
    await expect(packs).toHaveCount(4);
    await expect(packs.nth(0)).toHaveAttribute("data-pack-id", "edge-seo");
    await expect(packs.nth(1)).toHaveAttribute("data-pack-id", "house-rules");
    await expect(packs.nth(1)).toContainText("verified with key example-key");
    await expect(page.getByTestId("rp-license")).toContainText("Example licence, expires 2027-01-01; see the publisher");
    await expect(packs.nth(1).getByTestId("rp-pack-warnings")).toContainText("deprecated kind");
    await expect(packs.nth(2).locator(".state-badge")).toHaveText("duplicate id");
    await expect(packs.nth(3).locator(".state-badge")).toHaveText("refused");
    await expect(packs.nth(3).getByTestId("rp-pack-error")).toContainText("signature does not verify");
    await expect(page.getByTestId("rp-overlap-warnings")).toContainText("title owned by edge-seo");
  });

  test("a file the server has not read yet is shown as starting and asked for again", async ({ page }) => {
    await page.clock.install();
    await mockAdmin(page, "pagespeed_admin", replies((call) => (call === 0 ? R.NOT_READ : R.ONE)));
    await openConsole(page, "pagespeed_admin", "#/rule-packs");
    await ready(page);
    await expect(page.getByTestId("rp-not-loaded-yet")).toBeVisible();
    await expect(page.getByTestId("rp-none-configured")).toHaveCount(0);
    await expect(page.getByTestId("rp-pack").locator(".state-badge")).toHaveText("not read by this process");
    await page.clock.runFor(5_000);
    await expect(page.getByTestId("rp-not-loaded-yet")).toHaveCount(0);
    await expect(page.getByTestId("rp-pack").locator(".state-badge")).toHaveText("loaded");
  });
});

test.describe("the answer first", () => {
  test("one pack: the first line says what is configured and what it did, before the configuration", async ({ page }) => {
    await mockAdmin(page, "pagespeed_admin", replies(F.ok(R.status({ packs: [R.PACK_EDGE], pack: "edge-seo", rows: [], counters: R.REAL_COUNTERS }))));
    await openConsole(page, "pagespeed_admin", "#/rule-packs");
    await ready(page);
    await expect(page.getByTestId("rp-lead-configured")).toHaveText("1 pack file for this host, in report mode.");
    await expect(page.getByTestId("rp-lead-effect")).toHaveText(
      "99 pages evaluated on this host since the web server started or reloaded: 141 changes would apply, on 13 pages; none applied.",
    );
    const leadBox = await page.getByTestId("rp-lead").boundingBox();
    const configBox = await page.getByTestId("rp-config").boundingBox();
    expect(leadBox!.y).toBeLessThan(configBox!.y);
  });

  test("counters are a table without the zeros, which a switch shows", async ({ page }) => {
    await mockAdmin(page, "pagespeed_admin", replies(F.ok(R.status({ packs: [R.PACK_EDGE], pack: "edge-seo", counters: R.REAL_COUNTERS }))));
    await openConsole(page, "pagespeed_admin", "#/rule-packs");
    await ready(page);
    const rows = page.getByTestId("rp-counter");
    await expect(rows).toHaveCount(5);
    await expect(page.getByTestId("rp-counters-table").getByRole("rowheader", { name: /^decisions_would_apply/ })).toBeVisible();
    await expect(rows.filter({ hasText: "decisions_would_apply" })).toContainText("141");
    await expect(rows.filter({ hasText: "decisions_would_apply" })).toContainText("would have changed the page");
    await expect(page.getByTestId("rp-counters-note")).toContainText("For this host, since the web server started or reloaded");
    await page.getByTestId("rp-hide-zero").uncheck();
    await expect(rows).toHaveCount(Object.keys(R.REAL_COUNTERS).length);
  });

  test("the whole-server page: a host's pack the answering process has not read, but the log shows in use", async ({ page }) => {
    await mockAdmin(page, "pagespeed_global_admin", replies(R.GLOBAL_VHOST_UNREAD, F.CONFIG_GLOBAL));
    await openConsole(page, "pagespeed_global_admin", "#/rule-packs");
    await ready(page);
    await expect(page.getByTestId("rp-lead-configured")).toHaveText("1 pack file on demo.example.test, in report mode.");
    await expect(page.getByTestId("rp-lead-effect")).toContainText("141 changes would apply, on 13 pages; none applied.");
    // The whole-server filter is off, and the heading says whose setting that is.
    await expect(page.locator("#rp-config-heading")).toHaveText("Whole-server configuration");
    await expect(page.getByTestId("rp-filter-enabled")).toHaveText("off");
    const vhost = page.getByTestId("rp-vhost");
    await expect(vhost.locator(".pack-head .pack-id")).toHaveText("demo.example.test");
    await expect(vhost).toContainText("filter on");
    const pack = page.getByTestId("rp-vhost-pack");
    await expect(pack.locator(".state-badge")).toHaveText("in use");
    await expect(pack).toContainText("edge-seo");
    await expect(pack).toContainText("0.1.0");
    await expect(pack).not.toContainText("not read yet");
    await expect(pack).not.toContainText("no pack read");
    await expect(page.getByTestId("rp-vhost-pack-explain")).toContainText("2 decisions of edge-seo");
    await expect(page.getByTestId("rp-vhost-pack-explain")).toContainText("has not read the file yet");
    await expect(page.getByTestId("rp-vhost-pack-explain")).toContainText("Latest decision 2026-10-11 12:00:04");
    await expect(page.getByTestId("rp-vhost-log")).toBeVisible();
    await expect(page.getByTestId("rp-counters-note")).toContainText("For the whole server");
  });

  test("a per-host console of a server with one set of counters says they are the whole server's", async ({ page }) => {
    const config = F.ok({ config: "", effective_config: "", scope: "vhost", host: "www.example.test:80", per_host_statistics: false });
    await mockAdmin(page, "pagespeed_admin", replies(F.ok(R.status({ packs: [R.PACK_EDGE], pack: "edge-seo", rows: [], counters: R.REAL_COUNTERS })), config));
    await openConsole(page, "pagespeed_admin", "#/rule-packs");
    await ready(page);
    await expect(page.getByTestId("rp-lead-effect")).toHaveText(
      "99 pages evaluated for the whole server since the web server started or reloaded (this server keeps one set of counters, not one per host): 141 changes would apply, on 13 pages; none applied.",
    );
    await expect(page.getByTestId("rp-counters-note")).toContainText(
      "For the whole server (this server keeps one set of counters, not one per host), since the web server started or reloaded",
    );
  });

  test("counters at 0 beside this host's logged decisions read as the counters', not 'No page evaluated'", async ({ page }) => {
    const counters = Object.fromEntries(Object.keys(R.REAL_COUNTERS).map((k) => [k, 0]));
    await mockAdmin(page, "pagespeed_admin", replies(F.ok(R.status({ packs: [R.PACK_EDGE], pack: "edge-seo", rows: [R.row({})], counters }))));
    await openConsole(page, "pagespeed_admin", "#/rule-packs");
    await ready(page);
    await expect(page.getByTestId("rp-lead-effect")).toHaveText(
      "The counters show no page evaluated on this host since the web server started or reloaded; the decision log below holds 1 decision.",
    );
  });

  test("a pack used hours ago reads 'used today', not 'in use'; another pack's log leaves its evidence", async ({ page }) => {
    const unread = { ...R.PACK_EDGE, state: "none", id: null, version: null, publisher: null, sha256: null, last_event_at: null };
    const vhosts = [{ ...R.VHOST_DEMO, host: "demo.example.test:0", packs: [unread] }];
    const at = (pack: string | null) => {
      const house = pack === "house-rules";
      const body = R.status({
        scope: "global",
        packs: [R.PACK_HOUSE],
        pack: house ? "house-rules" : "edge-seo",
        counters: R.REAL_COUNTERS,
        vhosts,
        rows: house
          ? [R.row({ at: "2026-10-11T12:00:03Z", host: "demo.example.test", pack_id: "house-rules", pack_version: "2.0.0" })]
          : [R.row({ at: "2026-10-11T09:00:00Z", host: "demo.example.test" })],
      });
      return { status: 200, body };
    };
    await mockAdmin(page, "pagespeed_global_admin", replies((_n, req) => at(req.url.searchParams.get("pack")), F.CONFIG_GLOBAL));
    await openConsole(page, "pagespeed_global_admin", "#/rule-packs");
    await ready(page);
    const badge = page.getByTestId("rp-vhost-pack").locator(".state-badge");
    // The latest decision is three hours before the answer: used today, maybe not now.
    await expect(badge).toHaveText("used today");
    await expect(page.getByTestId("rp-vhost-pack-explain")).toContainText("Today's decision log holds 1 decision of edge-seo.");
    await page.getByTestId("rp-tail-pack").getByRole("combobox").selectOption("house-rules");
    await expect(page.getByTestId("rp-decision").first()).toContainText("house-rules");
    // The chosen pack's log is no evidence about the host's file: the default read's stands.
    await expect(page.getByTestId("rp-vhost-pack").locator(".pack-id")).toHaveText("edge-seo");
    await expect(badge).toHaveText("used today");
  });

  test("a per-host console counts for its host: zeros are this host's, not the server's", async ({ page }) => {
    await mockAdmin(page, "pagespeed_admin", replies(R.VHOST_NONE_ZERO));
    await openConsole(page, "pagespeed_admin", "#/rule-packs");
    await ready(page);
    await expect(page.getByTestId("rp-counters-note")).toContainText("For this host");
    await expect(page.getByTestId("rp-counters")).not.toContainText("across the server");
    await expect(page.getByTestId("rp-counters-all-zero")).toHaveText("Every rule pack counter is 0.");
    await expect(page.getByTestId("rp-lead")).toHaveCount(0);
  });
});

test.describe("the whole-server page and the virtual hosts", () => {
  test("a pack configured only on a virtual host is listed, with its decisions", async ({ page }) => {
    await mockAdmin(page, "pagespeed_global_admin", replies(R.GLOBAL_VHOST_ONLY, F.CONFIG_GLOBAL));
    await openConsole(page, "pagespeed_global_admin", "#/rule-packs");
    await ready(page);
    // Not the contradictory "No rule pack is configured" while a host has one.
    await expect(page.getByTestId("rp-none-configured")).toHaveCount(0);
    await expect(page.getByTestId("rp-per-vhost-only")).toContainText("one host configures its own");
    const headings = await page.locator("main h2").allTextContents();
    expect(headings).toEqual(["Whole-server configuration", "Packs", "Hosts", "Counters", "Decisions"]);
    const vhost = page.getByTestId("rp-vhost");
    await expect(vhost).toHaveCount(1);
    await expect(vhost).toContainText("demo.example.test:80");
    await expect(page.getByTestId("rp-lead-configured")).toHaveText("1 pack file on demo.example.test:80, in report mode.");
    const pack = page.getByTestId("rp-vhost-pack");
    await expect(pack).toContainText("edge-seo");
    await expect(pack).toContainText("/etc/packs/edge.json");
    await expect(pack.locator(".state-badge")).toHaveText("loaded");
    await expect(page.getByTestId("rp-decision")).toHaveCount(3);
  });

  test("nothing configured anywhere still says so", async ({ page }) => {
    await mockAdmin(page, "pagespeed_global_admin", replies(R.GLOBAL_NONE, F.CONFIG_GLOBAL));
    await openConsole(page, "pagespeed_global_admin", "#/rule-packs");
    await ready(page);
    await expect(page.getByTestId("rp-none-configured")).toContainText("No rule pack is configured");
    await expect(page.getByTestId("rp-vhosts")).toHaveCount(0);
  });

  test("a virtual host's pack opens its decision log", async ({ page }) => {
    await mockAdmin(page, "pagespeed_global_admin", replies(R.GLOBAL_VHOST_ONLY, F.CONFIG_GLOBAL));
    await openConsole(page, "pagespeed_global_admin", "#/rule-packs");
    await ready(page);
    await page.getByTestId("rp-vhost-log").click();
    await expect(page).toHaveURL(/#\/rule-packs\?pack=edge-seo/);
  });
});

test.describe("the decisions", () => {
  test("filters by pack, action, reason and rule, and clears them", async ({ page }) => {
    await mockAdmin(page, "pagespeed_admin", replies(R.TWO_BY_PACK));
    await openConsole(page, "pagespeed_admin", "#/rule-packs");
    await ready(page);
    const rows = page.getByTestId("rp-decision");
    await expect(rows).toHaveCount(3);
    await page.getByTestId("rp-filter-action").selectOption("none");
    await expect(rows).toHaveCount(1);
    await expect(rows.first()).toContainText("title-keep");
    await expect(page.getByTestId("rp-count")).toHaveText("Showing 1 of the 3 read from the log");
    await page.getByTestId("rp-clear").click();
    await expect(rows).toHaveCount(3);
    await page.getByTestId("rp-filter-reason").selectOption("present");
    await expect(rows).toHaveCount(1);
    await page.getByTestId("rp-clear").click();
    await page.getByTestId("rp-filter-rule").fill("CANON");
    await expect(rows).toHaveCount(2);
    await page.getByTestId("rp-filter-pack").selectOption("edge-seo");
    await expect(rows).toHaveCount(2);
    await page.getByTestId("rp-filter-rule").fill("nothing-like-this");
    await expect(page.getByTestId("rp-tail-none-match")).toBeVisible();
    await expect(page.getByTestId("rp-decisions")).toHaveCount(0);
  });

  test("the selector loads another pack's log and the address carries it", async ({ page }) => {
    const mock = await mockAdmin(page, "pagespeed_admin", replies(R.TWO_BY_PACK));
    await openConsole(page, "pagespeed_admin", "#/rule-packs");
    await ready(page);
    await expect(page.getByTestId("rp-decision")).toHaveCount(3);
    await page.getByTestId("rp-tail-pack").getByRole("combobox").selectOption("house-rules");
    await expect(page).toHaveURL(/#\/rule-packs\?pack=house-rules$/);
    await expect(page.getByTestId("rp-decision")).toHaveCount(1);
    await expect(page.getByTestId("rp-decision").first()).toContainText("robots-meta");
    expect(mock.calls("rule_packs")).toBeGreaterThanOrEqual(2);
    await expect(page.getByTestId("rp-raw-log")).toHaveAttribute("href", "/pagespeed_admin/rule_packs?raw=1&pack=house-rules");
    await expect(page.getByTestId("rp-server-page")).toHaveAttribute("href", "/pagespeed_admin/rule_packs?pack=house-rules");
  });

  test("the selector changes the log in place: it keeps the focus, the filters and the host lens", async ({ page }) => {
    await mockAdmin(page, "pagespeed_global_admin", replies(R.TWO_BY_PACK, F.CONFIG_GLOBAL));
    await openConsole(page, "pagespeed_global_admin", "#/rule-packs?lens=www.example.test");
    await ready(page);
    await page.evaluate(() => document.querySelector("main h1")!.setAttribute("data-mark", "1"));
    await page.getByTestId("rp-filter-rule").fill("robots");
    const select = page.getByTestId("rp-tail-pack").getByRole("combobox");
    await select.focus();
    await select.selectOption("house-rules");
    await expect(page).toHaveURL(/#\/rule-packs\?lens=www\.example\.test&pack=house-rules$/);
    await expect(page.getByTestId("rp-raw-log")).toHaveAttribute("href", /pack=house-rules$/);
    await expect(select).toBeFocused();
    await expect(select).toHaveValue("house-rules");
    await expect(page.locator("main h1[data-mark='1']")).toHaveCount(1);
    await expect(page.getByTestId("rp-filter-rule")).toHaveValue("robots");
    // Back to the first pack: the address names it, and a reload shows the same log.
    await select.selectOption("edge-seo");
    await expect(page).toHaveURL(/#\/rule-packs\?lens=www\.example\.test&pack=edge-seo$/);
    await expect(page.getByTestId("rp-raw-log")).toHaveAttribute("href", /pack=edge-seo$/);
    await expect(select).toBeFocused();
  });

  test("a pack whose log cannot be read yet: the page says whose decisions it still shows", async ({ page }) => {
    let failing = false;
    await mockAdmin(
      page,
      "pagespeed_admin",
      replies((call, request) =>
        failing && request.url.searchParams.get("pack") === "house-rules" ? F.MODULE_FAILURE : R.TWO_BY_PACK(call, request),
      ),
    );
    await openConsole(page, "pagespeed_admin", "#/rule-packs");
    await ready(page);
    await expect(page.getByTestId("rp-decision")).toHaveCount(3);
    await expect(page.getByTestId("rp-tail-pending")).toHaveCount(0);
    failing = true;
    const select = page.getByTestId("rp-tail-pack").getByRole("combobox");
    await select.selectOption("house-rules");
    const pending = page.getByTestId("rp-tail-pending");
    await expect(pending).toContainText("house-rules has not been read yet");
    await expect(pending).toContainText("still those of edge-seo");
    await expect(select).toHaveValue("house-rules");
    await expect(page.getByTestId("rp-decision")).toHaveCount(3);
    await expect(page.getByTestId("rp-raw-log")).toHaveAttribute("href", /pack=edge-seo$/);
    failing = false;
    await page.getByRole("button", { name: "Refresh", exact: true }).click();
    await expect(pending).toHaveCount(0);
    await expect(page.getByTestId("rp-decision")).toHaveCount(1);
    await expect(select).toHaveValue("house-rules");
  });

  test("a link to another pack's log opens the page afresh after the selector changed it", async ({ page }) => {
    await mockAdmin(page, "pagespeed_admin", replies(R.TWO_BY_PACK));
    await openConsole(page, "pagespeed_admin", "#/rule-packs?pack=house-rules");
    await ready(page);
    await expect(page.getByTestId("rp-decision")).toHaveCount(1);
    const select = page.getByTestId("rp-tail-pack").getByRole("combobox");
    await select.selectOption("edge-seo");
    await expect(page).toHaveURL(/#\/rule-packs\?pack=edge-seo$/);
    await expect(page.getByTestId("rp-decision")).toHaveCount(3);
    await page.evaluate(() => document.querySelector("main h1")!.setAttribute("data-mark", "1"));
    // The address the page was opened with, followed again.
    await page.evaluate(() => {
      window.location.hash = "#/rule-packs?pack=house-rules";
    });
    await ready(page);
    await expect(page.locator("main h1[data-mark='1']")).toHaveCount(0);
    await expect(select).toHaveValue("house-rules");
    await expect(page.getByTestId("rp-decision")).toHaveCount(1);
  });

  test("raw log and server page links point at the console that is open", async ({ page }) => {
    await mockAdmin(page, "renamed_admin", replies(R.ONE));
    await openConsole(page, "renamed_admin", "#/rule-packs");
    await ready(page);
    await expect(page.getByTestId("rp-raw-log")).toHaveAttribute("href", "/renamed_admin/rule_packs?raw=1&pack=edge-seo");
    await expect(page.getByTestId("rp-server-page")).toHaveAttribute("href", "/renamed_admin/rule_packs?pack=edge-seo");
  });

  const NOTES: Array<[string, string]> = [
    ["missing", "No decision log exists"],
    ["log_dir_not_set", "LogDir is not set"],
    ["error", "could not be read: permission denied"],
  ];
  for (const [status, text] of NOTES) {
    test(`a ${status} decision log is explained`, async ({ page }) => {
      await mockAdmin(
        page,
        "pagespeed_admin",
        replies(F.ok(R.status({ packs: [R.PACK_EDGE], pack: "edge-seo", status, error: status === "error" ? "permission denied" : null }))),
      );
      await openConsole(page, "pagespeed_admin", "#/rule-packs");
      await ready(page);
      await expect(page.getByTestId("rp-tail-note")).toContainText(text);
      // A log that cannot exist has no "latest decisions in the log of …" line and no raw-log link.
      await expect(page.getByTestId("rp-tail-lead")).toHaveCount(status === "log_dir_not_set" ? 0 : 1);
    });
  }

  test("no rule pack file: only the reason, no heading for a log and no raw-log link", async ({ page }) => {
    await mockAdmin(page, "pagespeed_admin", replies(F.ok(R.status({ packs: [], status: "no_pack_file" }))));
    await openConsole(page, "pagespeed_admin", "#/rule-packs");
    await expect(page.getByTestId("rp-tail-note")).toHaveText("No rule pack file is configured, so there is no decision log.");
    await expect(page.getByTestId("rp-tail-lead")).toHaveCount(0);
    await expect(page.getByTestId("rp-raw-log")).toHaveCount(0);
  });

  test("an empty log reads as 'no decisions yet'", async ({ page }) => {
    await mockAdmin(page, "pagespeed_admin", replies(F.ok(R.status({ packs: [R.PACK_EDGE], pack: "edge-seo", rows: [] }))));
    await openConsole(page, "pagespeed_admin", "#/rule-packs");
    await ready(page);
    await expect(page.getByTestId("rp-tail-empty")).toBeVisible();
    // Nothing to filter: no filters over the empty log.
    for (const id of ["rp-filter-pack", "rp-filter-action", "rp-filter-reason", "rp-filter-rule", "rp-count"]) {
      await expect(page.getByTestId(id)).toHaveCount(0);
    }
  });
});

test.describe("the decision log's layout", () => {
  const LONG_HOST = "a-rather-long-subdomain-name-for-a-demo.www.example-company-with-a-long-name.test";
  const longRows = [
    R.row({ at: "2026-10-11T12:00:02Z", host: LONG_HOST, path: "/a/fairly/deep/path/to/a/page/that/is/long.html", reason: "missing" }),
    R.row({ at: "2026-10-11T12:00:01Z", host: LONG_HOST, path: "/b", action: "none", reason: "present", rule: "title-keep" }),
  ];
  const reply = () => replies(F.ok(R.status({ packs: [R.PACK_EDGE], pack: "edge-seo", rows: longRows })));

  test("at desktop width: the rule, action and reason come first, a shared host and pack are said once above, and nothing is cut", async ({ page }) => {
    await page.setViewportSize({ width: 1440, height: 900 });
    await mockAdmin(page, "pagespeed_admin", reply());
    await openConsole(page, "pagespeed_admin", "#/rule-packs");
    await ready(page);
    const heads = await page.getByTestId("rp-decisions").locator("thead th").allTextContents();
    expect(heads).toEqual(["Time (UTC+00:00)", "Rule", "Action", "Reason", "Path"]);
    await expect(page.getByTestId("rp-shared")).toHaveText(`Every decision shown is for host ${LONG_HOST}, by pack edge-seo@0.1.0.`);
    // The table fits its frame: no column is scrolled out of view.
    const fits = await page.getByTestId("rp-decisions").evaluate((t) => t.scrollWidth <= t.parentElement!.clientWidth + 1);
    expect(fits).toBe(true);
    const path = page.getByTestId("rp-decision").first().locator("td[data-label='Path']");
    const cut = await path.evaluate((el) => el.scrollWidth > el.clientWidth + 1);
    expect(cut).toBe(false);
  });

  test("rows of several hosts keep the host and pack columns, last", async ({ page }) => {
    await mockAdmin(page, "pagespeed_admin", replies(R.TWO_BY_PACK));
    await openConsole(page, "pagespeed_admin", "#/rule-packs");
    await ready(page);
    const heads = await page.getByTestId("rp-decisions").locator("thead th").allTextContents();
    expect(heads.slice(1)).toEqual(["Rule", "Action", "Reason", "Path", "Host"]);
    await expect(page.getByTestId("rp-shared")).toHaveText("Every decision shown is by pack edge-seo@0.1.0.");
  });

  test("below 900 px each decision is a card of labelled values", async ({ page }) => {
    await page.setViewportSize({ width: 800, height: 900 });
    await mockAdmin(page, "pagespeed_admin", replies(R.TWO_BY_PACK));
    await openConsole(page, "pagespeed_admin", "#/rule-packs");
    await ready(page);
    const row = page.getByTestId("rp-decision").first();
    expect(await row.evaluate((el) => getComputedStyle(el).display)).toBe("block");
    expect(await row.locator("td[data-label='Host']").evaluate((el) => getComputedStyle(el, "::before").content)).toBe('"Host"');
    const fits = await page.evaluate(() => document.scrollingElement!.scrollWidth <= document.scrollingElement!.clientWidth + 1);
    expect(fits).toBe(true);
  });
});

test.describe("the console around it", () => {
  test("a status the module cannot give is a load error, not an empty page", async ({ page }) => {
    await mockAdmin(page, "pagespeed_admin", replies({ status: 404, body: { error: "Unknown admin page: rule_packs" } }));
    await openConsole(page, "pagespeed_admin", "#/rule-packs");
    await expect(page.getByRole("heading", { level: 1, name: "Rule packs" })).toBeVisible();
    await expect(page.getByTestId("rp-config")).toHaveCount(0);
    await expect(page.getByRole("alert")).toBeVisible();
  });

  test("the host lens narrows the whole-server console's decisions to one host", async ({ page }) => {
    await mockAdmin(page, "pagespeed_global_admin", replies(R.GLOBAL_TWO, F.CONFIG_GLOBAL));
    await openConsole(page, "pagespeed_global_admin", "#/rule-packs");
    await ready(page);
    await expect(page.getByTestId("rp-decision")).toHaveCount(3);
    // The list offers the hosts the optimizer served, the same on every
    // page; a host only the decision log names is chosen through the address.
    await expect(page.getByTestId("host-lens").getByRole("option", { name: "cdn.example.test" })).toHaveCount(0);
    await page.goto(`${ORIGIN}/pagespeed_global_admin/#/rule-packs?lens=cdn.example.test`);
    await expect(page.getByTestId("rp-decision")).toHaveCount(1);
    await expect(page.getByTestId("rp-lens")).toContainText("cdn.example.test");
    await expect(page.getByTestId("lens-note")).toHaveCount(0);
  });

  test("a per-host console has no host lens control and shows every row it is given", async ({ page }) => {
    await mockAdmin(page, "pagespeed_admin", replies(R.ONE));
    await openConsole(page, "pagespeed_admin", "#/rule-packs");
    await ready(page);
    await expect(page.getByTestId("host-lens")).toHaveCount(0);
    await expect(page.getByTestId("rp-decision")).toHaveCount(3);
  });

  test("fits a phone without sideways page scroll", async ({ page }) => {
    await page.setViewportSize({ width: 375, height: 800 });
    await mockAdmin(page, "pagespeed_admin", replies(R.TWO_BY_PACK));
    await openConsole(page, "pagespeed_admin", "#/rule-packs");
    await ready(page);
    const fits = await page.evaluate(() => document.scrollingElement!.scrollWidth <= document.scrollingElement!.clientWidth + 1);
    expect(fits).toBe(true);
  });
});

test.describe("times in the reader's time zone", () => {
  test.use({ timezoneId: "Europe/Amsterdam" });
  test("a decision's time is local, as on Logs, with the zone in the head and UTC on hover", async ({ page }) => {
    await mockAdmin(page, "pagespeed_admin", replies(R.TWO_BY_PACK));
    await openConsole(page, "pagespeed_admin", "#/rule-packs");
    await ready(page);
    const table = page.getByTestId("rp-decisions");
    await expect(table.locator("thead th").first()).toHaveText("Time (UTC+02:00)");
    // 12:00:02 UTC is 14:00:02 in Amsterdam on 2026-10-11 (summer time).
    const cell = table.locator("tbody tr").first().locator("td").first();
    await expect(cell).toHaveText("2026-10-11 14:00:02");
    await expect(cell).toHaveAttribute("title", "2026-10-11T12:00:02Z");
  });
});

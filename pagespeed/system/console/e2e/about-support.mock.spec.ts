// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.

// About and Support. Self-contained (support/mock-admin.ts); run after build.sh.

import { readFileSync } from "node:fs";
import { expect, test } from "@playwright/test";
import * as F from "./support/fixtures";
import { mockAdmin, openConsole } from "./support/mock-admin";

test.use({ locale: "en-US", timezoneId: "UTC" });

// A build stamp: a release or `git describe` version, or the fixed "source"
// stamp that pagespeed/system/console/build.sh uses by default.
const STAMP = /^\s*(v\d+\.\d+\.\d+\S*|source)\s*$/;

test.describe("About and Support", () => {
  test("About: the build stamp under its two labels, the optimizer version, the documentation", async ({ page }) => {
    await mockAdmin(page, "pagespeed_admin", F.allReplies());
    await openConsole(page, "pagespeed_admin", "#/about");
    // The module and the console ship from one build: one stamp, shown once
    // per label (module build, console build), and nowhere else on the page.
    // Counted as whole element texts: the fixed stamp of a build from source,
    // "source", is also a word of the page's prose.
    const build = (await page.locator(".topbar-version").getAttribute("title"))?.trim() ?? "";
    expect(build).not.toBe("");
    await expect(page.getByTestId("about-console-version")).toHaveText(build);
    await expect(page.getByTestId("about-module-version")).toContainText(build);
    await expect(page.locator("main").getByText(build, { exact: true })).toHaveCount(2);
    await expect(page.getByTestId("about-optimizer-version")).toHaveText("2.0.41 (52344ff)");
    await expect(page.getByRole("link", { name: "Admin console documentation" })).toHaveAttribute(
      "href",
      "https://modpagespeed.com/docs/admin-console/",
    );
  });

  test("About: what this console shows, the module and the optimizer in two sentences", async ({ page }) => {
    await mockAdmin(page, "pagespeed_admin", F.allReplies());
    await openConsole(page, "pagespeed_admin", "#/about");
    const section = page.getByTestId("about-console");
    await expect(section.getByRole("heading", { level: 2 })).toHaveText("What this console shows");
    await expect(section.locator("p").first()).toHaveText(
      "The module runs inside the web server and rewrites pages as they are served. The optimizer is a separate " +
        "service that prepares smaller versions of images, CSS and JavaScript; the module serves them from the " +
        "optimizer's cache.",
    );
  });

  test("About: the Cache page in one sentence and the full cache map, with no read of its own", async ({ page }) => {
    const asked: string[] = [];
    page.on("request", (r) => asked.push(new URL(r.url()).pathname));
    await mockAdmin(page, "pagespeed_admin", F.allReplies());
    await openConsole(page, "pagespeed_admin", "#/about");
    await expect(page.getByTestId("about-cache-page")).toHaveText(
      "The Cache page shows what the module and the optimizer keep as one cache.",
    );
    const map = page.getByTestId("about-console").getByTestId("cache-map");
    await expect(map.getByRole("heading", { level: 3 })).toHaveText("How the cache answers a request");
    await expect(map.getByTestId("cache-map-picture")).toBeVisible();
    // The full map: no lane is muted and no "not in use" note is drawn.
    await expect(map.locator(".muted")).toHaveCount(0);
    await expect(map).not.toContainText("not in use on this server");
    await map.getByText("Read as text").click();
    await expect(map.locator("ol li")).toHaveText([
      "An HTML page request is answered from a stored page when the HTML cache has one it may use for this request, and by the origin when it does not.",
      "Either way the module rewrites the page, and the web server compresses and sends it.",
      "While rewriting, the module looks up earlier rewrite results, by default in memory first, then on disk.",
      "A CSS, JavaScript or image request is answered with an optimized copy, or the stored original, when the optimizer's cache has one, and by the origin when it does not.",
      "Stored pages and optimized files are kept in the optimizer's cache. Rewrite results and rewritten files are kept in the module's cache.",
    ]);
    // About asks for nothing the map would need: no statistics, histograms or cache read (the shell's
    // own configuration read is on every page).
    expect(asked.filter((p) => /stats_json|statistics|cache|histograms/.test(p))).toEqual([]);
  });

  test("About on a phone: the cache map is its open list, with no picture", async ({ page }) => {
    await page.setViewportSize({ width: 390, height: 844 });
    await mockAdmin(page, "pagespeed_admin", F.allReplies());
    await openConsole(page, "pagespeed_admin", "#/about");
    const map = page.getByTestId("cache-map");
    await expect(map.getByTestId("cache-map-text")).toHaveAttribute("open", "");
    await expect(map.locator("ol li")).toHaveCount(5);
    await expect(map.locator("svg")).toHaveCount(0);
  });

  test("About: the rewrite cache in one glossary line, its option in mono", async ({ page }) => {
    await mockAdmin(page, "pagespeed_admin", F.allReplies());
    await openConsole(page, "pagespeed_admin", "#/about");
    const line = page.getByTestId("about-glossary-rewrite-cache");
    await expect(line).toHaveText(
      "Rewrite cache: the module's cache. Its rewrite results are what the documentation calls the metadata cache; " +
        "by default they are kept in shared memory and in the cache file under FileCachePath.",
    );
    await expect(line.locator("code")).toHaveText("FileCachePath");
  });

  test("About: where the pages of the old console went", async ({ page }) => {
    await mockAdmin(page, "pagespeed_admin", F.allReplies());
    await openConsole(page, "pagespeed_admin", "#/about");
    const section = page.getByTestId("about-old-console");
    await expect(section.getByRole("heading", { level: 2 })).toHaveText("Coming from the old console");
    await expect(section.locator("dt")).toHaveText(["Console (graphs)", "Message History"]);
    await expect(section.getByRole("link", { name: "Statistics, Graphs view" })).toHaveAttribute("href", "#/graphs");
    await section.getByRole("link", { name: "Logs, Module source" }).click();
    await expect(page).toHaveURL(/#\/logs\?source=module$/);
    await expect(page.getByRole("heading", { level: 1, name: "Logs" })).toBeVisible();
  });

  test("About without an optimizer says so", async ({ page }) => {
    await mockAdmin(page, "pagespeed_admin", { ...F.allReplies(), "v1/daemon/health": F.NOT_CONFIGURED });
    await openConsole(page, "pagespeed_admin", "#/about");
    await expect(page.getByTestId("about-optimizer-version")).toHaveText("Not configured");
  });

  test("the versions block names all three builds", async ({ page }) => {
    await mockAdmin(page, "pagespeed_admin", {
      ...F.allReplies(),
      "v1/daemon/health": F.HEALTH_OK,
    });
    await openConsole(page, "pagespeed_admin", "#/about");
    // The full module stamp, whatever this build's is: a version, or the
    // fixed "source" stamp of a build from source (CI, the committed snapshot).
    await expect(page.getByTestId("about-module-version")).toHaveText(STAMP);
    await expect(page.getByTestId("about-optimizer-version")).toContainText("2.0.41"); // the version F.HEALTH_OK serves
    await expect(page.getByTestId("about-optimizer-version")).toContainText("52344ff");
    await expect(page.getByTestId("about-console-version")).toHaveText(STAMP);
  });

  test("the shortcut dialog carries the same versions", async ({ page }) => {
    await mockAdmin(page, "pagespeed_admin", {
      ...F.allReplies(),
      "v1/daemon/health": F.HEALTH_OK,
    });
    await openConsole(page, "pagespeed_admin", "#/about");
    await page.locator(".shortcuts-button").click();
    const versions = page.getByTestId("shortcut-versions");
    await expect(versions).toContainText("2.0.41");
    await expect(versions).toContainText("52344ff");
    const stamp = (await page.locator(".topbar-version").getAttribute("title")) ?? "";
    await expect(versions).toContainText(stamp);
  });

  test("the shortcut dialog says when the optimizer is not configured", async ({ page }) => {
    await mockAdmin(page, "pagespeed_admin", { ...F.allReplies(), "v1/daemon/health": F.NOT_CONFIGURED });
    await openConsole(page, "pagespeed_admin", "#/statistics");
    await page.locator(".shortcuts-button").click();
    await expect(page.getByTestId("shortcut-versions")).toContainText("Not configured");
  });

  test("the top bar shows the tag with the full stamp in its tooltip", async ({ page }) => {
    await mockAdmin(page, "pagespeed_admin", F.allReplies());
    await openConsole(page, "pagespeed_admin", "#/about");
    const stamp = await page.locator(".topbar-version").getAttribute("title");
    expect(stamp).toBeTruthy();
    await expect(page.locator(".topbar-version")).toHaveText(/^(v\d+\.\d+\.\d+|source)$/);
  });

  test("the publisher is named on About, not in the top bar beside the connection state", async ({ page }) => {
    await mockAdmin(page, "pagespeed_admin", F.allReplies());
    await openConsole(page, "pagespeed_admin", "#/about");
    await expect(page.getByTestId("about-vendor")).toContainText("is published by We-Amp B.V.");
    await expect(page.getByTestId("about-vendor").getByRole("link", { name: "we-amp.com" })).toHaveAttribute("href", "https://we-amp.com/");
    await expect(page.locator(".topbar a[href='https://we-amp.com/']")).toHaveCount(0);
  });

  test("Support: one full stop after the vendor, and still dismissible", async ({ page }) => {
    await mockAdmin(page, "pagespeed_admin", F.allReplies());
    await openConsole(page, "pagespeed_admin", "#/support");
    const panel = page.getByTestId("support-panel");
    await expect(panel).toContainText("We-Amp B.V. It is open source");
    await expect(panel.getByRole("link", { name: "info@modpagespeed.com" })).toHaveAttribute(
      "href", "mailto:info@modpagespeed.com",
    );
    await expect(panel).not.toContainText("..");
    await page.getByRole("button", { name: "Dismiss support panel" }).click();
    await expect(panel).toHaveCount(0);
    await page.getByRole("button", { name: "Show again" }).click();
    await expect(panel).toBeVisible();
  });

  test("Support: the documentation stays after the panel is dismissed", async ({ page }) => {
    await mockAdmin(page, "pagespeed_admin", F.allReplies());
    await openConsole(page, "pagespeed_admin", "#/support");
    const heading = page.getByRole("heading", { name: "Documentation and help" });
    await expect(heading).toBeVisible();
    await expect(page.getByRole("link", { name: "Admin console documentation" })).toHaveAttribute(
      "href", "https://modpagespeed.com/docs/admin-console/",
    );
    await expect(page.getByRole("link", { name: "Questions, bugs and security reports" })).toHaveAttribute(
      "href", "https://modpagespeed.com/support/",
    );
    await expect(page.getByRole("link", { name: "Licensing", exact: true })).toHaveAttribute(
      "href", "https://we-amp.com/licensing/",
    );
    await page.getByRole("button", { name: "Dismiss support panel" }).click();
    await expect(page.getByTestId("support-panel")).toHaveCount(0);
    await expect(heading).toBeVisible();
    await expect(page.getByRole("button", { name: "Copy diagnostics" })).toBeVisible();
  });

  test("Support: the diagnostics bundle is shown when the page opens, read once from this console's pages", async ({ page }) => {
    const mock = await mockAdmin(page, "pagespeed_admin", {
      ...F.allReplies(),
      // As the module answers: the purge set by its name, so the console does not ask again by the old one.
      cache: (_, { url }) => (url.searchParams.has("purge_set") ? F.ok({ purge_set: "" }) : F.CACHE_STRUCTURE),
    });
    await openConsole(page, "pagespeed_admin", "#/support");
    await expect(page.getByRole("heading", { name: "Diagnostics", exact: true })).toBeVisible();
    const area = page.getByLabel("Diagnostics text");
    await expect(area).toHaveAttribute("readonly", "");
    await expect(area).toHaveValue(/^mod_pagespeed diagnostics\n/);
    const text = await area.inputValue();
    expect(text).toMatch(/^Build: (v\S+|source)$/m);
    expect(text).toContain("Console: this host (www.example.test:80)\n");
    expect(text).toMatch(/^Browser: Mozilla\/5\.0 .+$/m);
    expect(text).toContain("Web server: not reported\n");
    expect(text).toMatch(/^Module started: (unknown|\d{4}-\d\d-\d\dT.+)$/m);
    expect(text).toContain("Optimizer: 2.0.41 (52344ff)\n");
    expect(text).toMatch(/^Optimizer started: /m);
    expect(text).toContain("Configuration SHA-256: e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855\n");
    expect(text).toMatch(/^(Findings \(\d+, from one reading\):|Findings: none in one reading)$/m);
    expect(text).toMatch(/^Optimizer checks/m);
    expect(text).toContain("Key counters (since the web server started or reloaded):\n  page_load_count: ");
    expect(text).toMatch(/^Caches/m);
    expect(text).toMatch(/^Purging: /m);
    expect(text).toContain("[error] [Sat, 26 Sep 2026 10:04:00 GMT] [Error] [531] Fetch of https://www.example.test/a.css failed\n");
    expect(text).not.toContain("CycloneCache enabled");
    expect(text).toMatch(/\nLeft out of this bundle:\n- the configuration text \(its SHA-256 is above\)\n- query strings in addresses\n/);

    // "Read again" reads each source once more; copying reads nothing.
    const leaves = ["config", "stats_json", "v1/daemon/health", "v1/daemon/stats", "message_history", "cache"] as const;
    const before = Object.fromEntries(leaves.map((l) => [l, mock.calls(l)]));
    await page.getByRole("button", { name: "Read again" }).click();
    const delta = () => Object.fromEntries(leaves.map((l) => [l, mock.calls(l) - before[l]]));
    // message_history: one read serves the findings and the warning list; cache: the structure and the purge set.
    await expect.poll(delta).toEqual({ config: 1, stats_json: 1, "v1/daemon/health": 1, "v1/daemon/stats": 1, message_history: 1, cache: 2 });
    await expect(page.getByRole("button", { name: "Read again" })).toBeEnabled();
    await expect(page.getByTestId("diagnostics-status")).toHaveText("");
  });

  test("Support: on a public console the bundle carries the module's shortened paths and adds none of its own", async ({ page }) => {
    // The module shortens server paths in every public admin answer; the console passes its text on as sent.
    const PUBLIC = "Options\n  PublicAdminAccess (paa)   True\n  FileCachePath (afcp)   …/mod_pagespeed\n";
    await mockAdmin(page, "pagespeed_admin", {
      ...F.allReplies(),
      config: F.ok({ config: PUBLIC, effective_config: PUBLIC, scope: "vhost", host: "www.example.test:80", per_host_statistics: true }),
      cache: F.ok({
        ...(F.CACHE_STRUCTURE.body as Record<string, unknown>),
        backend_stats: "Cyclone cache '…/cyclone.dat' statistics:\nCurrent entries: 60000\n",
      }),
      message_history: F.ok({
        scope: "process",
        next: 1,
        messages: [{ severity: "warning", message: "[Sat, 26 Sep 2026 10:03:00 GMT] [Warning] [531] Slow read operation on file …/stats_log_www.example.test:0: 50.000ms" }],
      }),
    });
    await openConsole(page, "pagespeed_admin", "#/support");
    const area = page.getByLabel("Diagnostics text");
    await expect(area).toHaveValue(/^mod_pagespeed diagnostics\n/);
    const text = await area.inputValue();
    expect(text).toContain("Cyclone cache '…/cyclone.dat' statistics:");
    expect(text).toContain("Slow read operation on file …/stats_log_www.example.test:0");
    // No absolute server path that the module did not send.
    expect(text).not.toMatch(/(^|[\s'"(=])\/(var|mnt|etc|run|tmp|home|opt|usr|srv)\//m);
  });

  test("Support: Copy diagnostics copies the text that is shown", async ({ page }) => {
    await page.addInitScript(() => {
      Object.defineProperty(navigator, "clipboard", {
        configurable: true,
        value: {
          writeText: async (text: string) => {
            (window as unknown as { __copied: string }).__copied = text;
          },
        },
      });
    });
    const mock = await mockAdmin(page, "pagespeed_admin", F.allReplies());
    await openConsole(page, "pagespeed_admin", "#/support");
    const area = page.getByLabel("Diagnostics text");
    await expect(area).toHaveValue(/^mod_pagespeed diagnostics\n/);
    const config = mock.calls("config");
    await page.getByRole("button", { name: "Copy diagnostics" }).click();
    await expect(page.getByTestId("diagnostics-status")).toHaveText("Copied to the clipboard.");
    const copied = await page.evaluate(() => (window as unknown as { __copied: string }).__copied);
    expect(copied).toBe(await area.inputValue());
    expect(mock.calls("config")).toBe(config);
  });

  test("Support: when the browser refuses the clipboard, it points at the text box", async ({ page }) => {
    await page.addInitScript(() => {
      Object.defineProperty(navigator, "clipboard", {
        configurable: true,
        value: { writeText: async () => Promise.reject(new Error("denied")) },
      });
      document.execCommand = (() => false) as typeof document.execCommand;
    });
    await mockAdmin(page, "pagespeed_admin", F.allReplies());
    await openConsole(page, "pagespeed_admin", "#/support");
    await expect(page.getByLabel("Diagnostics text")).toHaveValue(/^mod_pagespeed diagnostics\n/);
    await page.getByRole("button", { name: "Copy diagnostics" }).click();
    await expect(page.getByTestId("diagnostics-status")).toContainText("select the text below");
  });

  test("Support: Download .txt saves the text that is shown", async ({ page }) => {
    await mockAdmin(page, "pagespeed_admin", F.allReplies());
    await openConsole(page, "pagespeed_admin", "#/support");
    const area = page.getByLabel("Diagnostics text");
    await expect(area).toHaveValue(/^mod_pagespeed diagnostics\n/);
    const [download] = await Promise.all([
      page.waitForEvent("download"),
      page.getByRole("button", { name: "Download .txt" }).click(),
    ]);
    expect(download.suggestedFilename()).toMatch(/^mod_pagespeed-diagnostics-\d{4}-\d\d-\d\dT\d\d-\d\d-\d\dZ\.txt$/);
    const path = await download.path();
    expect(readFileSync(path, "utf8")).toBe(await area.inputValue());
    await expect(page.getByTestId("diagnostics-status")).toHaveText("Downloaded as a text file.");
  });

  test("Support: query strings are removed unless kept; the configuration only when included, secrets replaced", async ({ page }) => {
    await mockAdmin(page, "pagespeed_admin", {
      ...F.allReplies(),
      config: F.ok({
        config: "",
        effective_config:
          "Options\n  FileCachePath (afcp)                /var/cache/mod_pagespeed/\n" +
          "  DownstreamCachePurgeSecret (dcps)   hunter2-example",
        scope: "vhost",
        host: "www.example.test:80",
      }),
      message_history: F.ok({
        scope: "process",
        next: 1,
        messages: [{ severity: "error", message: "Fetch of https://www.example.test/a.css?session=abc123 failed" }],
      }),
    });
    await openConsole(page, "pagespeed_admin", "#/support");
    const area = page.getByLabel("Diagnostics text");
    await expect(area).toHaveValue(/a\.css\?\[query removed\] failed/);
    expect(await area.inputValue()).not.toContain("session=abc123");
    expect(await area.inputValue()).not.toContain("FileCachePath");

    const keep = page.getByLabel("Keep query strings");
    const config = page.getByLabel("Include the configuration");
    await expect(keep).not.toBeChecked();
    await expect(config).not.toBeChecked();

    await keep.check();
    await expect(area).toHaveValue(/a\.css\?session=\[redacted\] failed/);
    await keep.uncheck();

    await config.check();
    await expect(area).toHaveValue(/FileCachePath \(afcp\) +\/var\/cache\/mod_pagespeed\//);
    const text = await area.inputValue();
    expect(text).toMatch(/DownstreamCachePurgeSecret \(dcps\) +\[redacted\]\n/);
    expect(text).not.toContain("hunter2-example");
    expect(text).toContain("- the values of options not known to be safe to share\n");
  });

  test("Support: where to send the bundle, next to the buttons", async ({ page }) => {
    await mockAdmin(page, "pagespeed_admin", F.allReplies());
    await openConsole(page, "pagespeed_admin", "#/support");
    const where = page.getByTestId("diagnostics-where");
    await expect(where).toContainText("Where to send it");
    await expect(where.getByRole("link", { name: "support page" })).toHaveAttribute("href", "https://modpagespeed.com/support/");
    await expect(where.getByRole("link", { name: "troubleshooting guide" })).toHaveAttribute(
      "href",
      "https://modpagespeed.com/docs/troubleshooting/#how-to-get-more-diagnostic-information",
    );
  });
});

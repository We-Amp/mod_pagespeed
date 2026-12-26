// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.

import { describe, expect, it } from "vitest";
import { SERVER_PAGE_LINKS, routes, type NavGroup } from "$lib/routes";
import { shortcutHelp } from "$lib/shortcuts";
import { isNavActive, navKeyHint, serverPageHref } from "./nav";

const labels = (group: NavGroup, isGlobal: boolean) =>
  routes.filter((r) => r.group === group && r.hidden !== true && (r.globalOnly !== true || isGlobal)).map((r) => r.label);

describe("the sidebar", () => {
  it("lists the primary pages by group, plus Help and diagnostics and About", () => {
    // Logs holds the module's messages too, so it sits with the pages every reader starts from.
    expect(labels("overview", true)).toEqual(["Overview", "Savings", "Graphs", "URLs", "Cache", "HTML cache", "Logs"]);
    expect(labels("module", true)).toEqual(["Statistics", "Histograms", "Configuration", "Rule packs"]);
    expect(labels("optimizer", true)).toEqual(["Optimizer"]);
    expect(labels("optimizer", false)).toEqual(["Optimizer"]);
    expect(labels("help", true)).toEqual(["Help and diagnostics", "About"]);
    expect(labels("overview", false)).toEqual(["Overview", "Savings", "Graphs", "Cache", "HTML cache", "Logs"]);
  });

  it("names the cache page Cache, in the sidebar and in the shortcut list", () => {
    // One cache, three features: never "Caches" as a label.
    for (const r of routes) expect(r.label, r.path).not.toBe("Caches");
    for (const h of shortcutHelp(true)) expect(h.description, h.keys).not.toMatch(/\bCaches\b/);
    expect(shortcutHelp(true).find((h) => h.keys === "g a")?.description).toBe("Go to Cache");
  });

  it("every hidden page names a visible parent, but the visitor view, which lives under none", () => {
    expect(routes.filter((x) => x.standalone === true).map((x) => x.path)).toEqual(["#/showcase"]);
    for (const r of routes.filter((x) => x.hidden === true && x.standalone !== true)) {
      expect(r.parent, r.path).toBeDefined();
      expect(routes.some((p) => p.path === r.parent && p.hidden !== true), r.path).toBe(true);
    }
  });
});

describe("isNavActive", () => {
  it("marks no entry current on a standalone page, even one that names a parent", () => {
    const standalone = { ...routes.find((r) => r.path === "#/showcase")!, parent: "#/overview" };
    const all = [...routes.filter((r) => r.path !== "#/showcase"), standalone];
    expect(all.filter((r) => r.path !== "#/showcase" && isNavActive(r, "#/showcase", all)).map((r) => r.path)).toEqual([]);
  });
  it("a URL's page lives under URLs on the whole-server console and under Overview on a per-vhost one", () => {
    const entry = (path: string) => routes.find((r) => r.path === path)!;
    expect(isNavActive(entry("#/urls"), "#/urls/detail", routes, true)).toBe(true);
    expect(isNavActive(entry("#/overview"), "#/urls/detail", routes, true)).toBe(false);
    expect(isNavActive(entry("#/overview"), "#/urls/detail", routes, false)).toBe(true);
    expect(isNavActive(entry("#/urls"), "#/urls/detail", routes, false)).toBe(false);
    // A page with an entry of its own marks only that entry, on both consoles.
    expect(isNavActive(entry("#/caches"), "#/html-cache", routes, false)).toBe(false);
    expect(isNavActive(entry("#/html-cache"), "#/html-cache", routes, false)).toBe(true);
  });

  it("a per-vhost parent is an entry that console's sidebar shows", () => {
    for (const r of routes.filter((x) => x.parentPerVhost !== undefined)) {
      const parent = routes.find((p) => p.path === r.parentPerVhost);
      expect(parent !== undefined && parent.hidden !== true && parent.globalOnly !== true, r.path).toBe(true);
    }
  });
});

describe("server-rendered page links", () => {
  it("Rule packs is a native console page after Configuration, no longer a link out", () => {
    expect(SERVER_PAGE_LINKS).toEqual([]);
    const module = routes.filter((r) => r.group === "module" && r.hidden !== true).map((r) => r.label);
    expect(module).toEqual(["Statistics", "Histograms", "Configuration", "Rule packs"]);
  });

  it("no link shadows a route's label, so each sidebar name stays unique", () => {
    for (const l of SERVER_PAGE_LINKS) expect(routes.some((r) => r.label === l.label), l.label).toBe(false);
  });

  it("points at the open console's own admin path", () => {
    expect(serverPageHref("/pagespeed_admin", "rule_packs")).toBe("/pagespeed_admin/rule_packs");
    expect(serverPageHref("/pagespeed_global_admin", "rule_packs")).toBe("/pagespeed_global_admin/rule_packs");
    expect(serverPageHref("/secret-admin/", "rule_packs")).toBe("/secret-admin/rule_packs");
    expect(serverPageHref("", "rule_packs")).toBe("/rule_packs");
  });
});

describe("navKeyHint", () => {
  it("names the shortcut of each page that has one", () => {
    expect(navKeyHint("#/statistics")).toBe("g s");
    expect(navKeyHint("#/optimizer")).toBe("g d");
    expect(navKeyHint("#/urls")).toBe("g u");
    expect(navKeyHint("#/overview")).toBe("g o");
    expect(navKeyHint("#/rule-packs")).toBe("g p");
  });

  it("a page only the whole-server console has carries no hint on a per-host one", () => {
    expect(navKeyHint("#/urls", false)).toBeNull();
    expect(navKeyHint("#/statistics", false)).toBe("g s");
  });

  it("a page without a shortcut, or an unknown path, has none", () => {
    expect(navKeyHint("#/support")).toBeNull();
    expect(navKeyHint("#/nope")).toBeNull();
  });
});

describe("isNavActive", () => {
  const byPath = (p: string) => routes.find((r) => r.path === p)!;

  it("a page is active on its own route only", () => {
    expect(isNavActive(byPath("#/statistics"), "#/statistics", routes)).toBe(true);
    expect(isNavActive(byPath("#/histograms"), "#/statistics", routes)).toBe(false);
  });

  it("a page with its own entry marks only that entry: the HTML cache, Graphs", () => {
    expect(isNavActive(byPath("#/caches"), "#/html-cache", routes)).toBe(false);
    expect(isNavActive(byPath("#/html-cache"), "#/html-cache", routes)).toBe(true);
    expect(isNavActive(byPath("#/optimizer"), "#/html-cache", routes)).toBe(false);
    expect(isNavActive(byPath("#/statistics"), "#/graphs", routes)).toBe(false);
    expect(isNavActive(byPath("#/graphs"), "#/graphs", routes)).toBe(true);
  });

  it("an unknown path marks nothing", () => {
    expect(routes.some((r) => isNavActive(r, "#/nope", routes))).toBe(false);
  });
});

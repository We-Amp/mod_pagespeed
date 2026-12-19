// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.

// The route table: plain data, no runes and no `window`, so it is
// unit-testable without a Svelte-aware transform (router.svelte.ts, which
// does need one for its `$state`, re-exports these for its callers).

import type { Component } from "svelte";

export type NavGroup = "overview" | "module" | "optimizer" | "help";

export interface Route {
  path: string;
  label: string;
  /** The sidebar entry's test id suffix (`nav-<id>`), when it is not the path's own name. */
  navId?: string;
  /** The page's own title when it differs from its sidebar label (the tab title and the h1). */
  title?: string;
  icon: string;
  group: NavGroup;
  /** Not in the sidebar (a detail view reached from another page). */
  hidden?: boolean;
  /** The sidebar entry this page lives under (a hidden page's parent is marked current). */
  parent?: string;
  /** The entry it lives under on a per-vhost console, where `parent` has no sidebar entry. */
  parentPerVhost?: string;
  /** Sidebar entry only on the whole-server console (the page itself still
   * loads on a per-vhost console and explains the scope there). */
  globalOnly?: boolean;
  /** The page narrows itself to the host filter; on any other page the shell says the filter does not apply. */
  hostAware?: boolean;
  /**
   * The leaves (path without query) the page reads. The sidebar marks the
   * entry "off" when the server has refused every one of them.
   */
  leaves?: string[];
  /** The leaves a per-vhost console reads, when fewer (Logs never asks the optimizer there). */
  leavesPerVhost?: string[];
  component: () => Promise<{ default: Component }>;
}

/** Navigation groups, in order; the overview stands alone above them. */
export const NAV_GROUPS: ReadonlyArray<{ id: NavGroup; label: string }> = [
  { id: "overview", label: "" },
  { id: "module", label: "Module" },
  { id: "optimizer", label: "Optimizer" },
  { id: "help", label: "Help" },
];

/**
 * A sidebar entry for a page the server renders itself (not a console
 * route): a plain same-tab anchor to `<admin path>/<leaf>`, listed after the
 * group's routes. Not part of `routes`: it has no hash path, component or
 * shortcut, and never becomes the current page.
 */
export interface ServerPageLink {
  label: string;
  group: NavGroup;
  /** The admin handler's leaf, e.g. "rule_packs" for `/pagespeed_admin/rule_packs`. */
  leaf: string;
}

export const SERVER_PAGE_LINKS: ReadonlyArray<ServerPageLink> = [];

export const routes: Route[] = [
  {
    path: "#/overview",
    label: "Overview",
    icon: "home",
    group: "overview",
    component: () => import("../pages/Overview.svelte"),
  },
  {
    path: "#/savings",
    label: "Savings",
    icon: "piggy-bank",
    group: "overview",
    hostAware: true,
    component: () => import("../pages/Savings.svelte"),
  },
  {
    path: "#/graphs",
    label: "Graphs",
    icon: "chart-line",
    group: "overview",
    hostAware: true,
    component: () => import("../pages/Graphs.svelte"),
  },
  {
    path: "#/urls",
    label: "URLs",
    icon: "link",
    group: "overview",
    globalOnly: true,
    hostAware: true,
    leaves: ["/v1/daemon/cache/urls"],
    component: () => import("../pages/Urls.svelte"),
  },
  {
    path: "#/urls/detail",
    label: "URL detail",
    icon: "link",
    group: "overview",
    hidden: true,
    // On every console: a per-vhost console answers with the module's half,
    // and reaches the page from "Inspect a URL" on Overview.
    parent: "#/urls",
    parentPerVhost: "#/overview",
    hostAware: true,
    component: () => import("../pages/UrlDetail.svelte"),
  },
  {
    path: "#/caches",
    label: "Cache",
    navId: "cache",
    icon: "database",
    group: "overview",
    component: () => import("../pages/Cache.svelte"),
  },
  // Reached from the Cache page (its Summary's first row), which the sidebar marks while it is open.
  {
    path: "#/html-cache",
    label: "HTML cache (experimental)",
    icon: "database",
    group: "overview",
    hidden: true,
    parent: "#/caches",
    component: () => import("../pages/HtmlCache.svelte"),
  },
  // The module's messages and the optimizer log in one place: with the pages every reader starts from.
  {
    path: "#/logs",
    label: "Logs",
    icon: "scroll",
    group: "overview",
    hostAware: true,
    leaves: ["/message_history", "/v1/daemon/logs"],
    leavesPerVhost: ["/message_history"],
    component: () => import("../pages/Logs.svelte"),
  },
  {
    path: "#/statistics",
    label: "Statistics",
    icon: "chart-bar",
    group: "module",
    component: () => import("../pages/Statistics.svelte"),
  },
  {
    path: "#/histograms",
    label: "Histograms",
    icon: "chart-area",
    group: "module",
    component: () => import("../pages/Histograms.svelte"),
  },
  {
    path: "#/configuration",
    label: "Configuration",
    icon: "cog",
    group: "module",
    leaves: ["/config"],
    component: () => import("../pages/Config.svelte"),
  },
  {
    path: "#/rule-packs",
    label: "Rule packs",
    icon: "package",
    group: "module",
    hostAware: true,
    leaves: ["/rule_packs"],
    component: () => import("../pages/RulePacks.svelte"),
  },
  {
    path: "#/optimizer",
    label: "Status",
    title: "Optimizer status",
    icon: "server",
    group: "optimizer",
    component: () => import("../pages/OptimizerStatus.svelte"),
  },
  {
    path: "#/support",
    label: "Help and diagnostics",
    icon: "heart",
    group: "help",
    component: () => import("../pages/Support.svelte"),
  },
  {
    path: "#/about",
    label: "About",
    icon: "info-circle",
    group: "help",
    component: () => import("../pages/About.svelte"),
  },
];

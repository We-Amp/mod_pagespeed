// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.

/**
 * The console's glossary: one name per thing, used by every page. A page
 * that names one of these imports it from here instead of spelling it out,
 * so a figure reads the same on Overview, Savings, Graphs and Optimizer status.
 */
export const TERMS = {
  /** The module's rewrite-time figure: bytes saved when a resource is optimized (inline scripts: on every page view; see REWRITE_TIME_NOTE). */
  savedByRewriting: "Saved at rewrite time",
  /** The delivered figure: original bytes minus bytes sent, over the optimized responses sent. */
  savedInDelivery: "Saved in delivery",
  /** The same figure where no family heading stands above it: the server's own rewriting only, never the optimizer cache's responses. */
  savedInDeliveryOwn: "Saved in delivery by this server",
  /** The optimizer's figure: transfer bytes saved on responses served from its cache. */
  savedByOptimizerCache: "Saved by the optimizer's cache",
  /** The share of requests answered with an optimized copy from the optimizer's cache. */
  servedOptimized: "Served optimized",
  /** The whole-server console's control that narrows pages to one host (`lens=` in the address). */
  hostFilter: "Host filter",
} as const;

/**
 * How the rewrite-time figure is counted. Stylesheets and images are counted
 * when they are first optimized; the optimized copy is then served from the
 * cache without being counted again. Inline scripts are minified again on
 * every page view that carries them, and counted each time, so the
 * JavaScript figure grows with traffic.
 */
export const REWRITE_TIME_NOTE =
  "Stylesheets, images and external scripts are counted when first optimized, not each time they are sent. " +
  "Inline scripts are minified again on every page view the module rewrites and counted each time, so their figure grows with traffic.";

/** The rewrite-time tables' note on the row that grows with every page view (see perViewRowKey). */
export const PER_VIEW_NOTE = {
  js: "JavaScript includes inline scripts, counted on every page view the module rewrites.",
  js_inline: "Inline scripts are counted on every page view the module rewrites; JavaScript is script files, counted when first optimized.",
} as const;

/** num_resource_fetch_failures in words: fetches for optimization without usable content, not only failed fetches. */
export const UNUSABLE_RESOURCES = "Resources not usable for optimization";

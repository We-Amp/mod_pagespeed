// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.

/** Sidebar helpers: the shortcut hint beside an entry, and which entry is current. */

import type { Route } from "$lib/routes";
import { goKeysFor } from "$lib/shortcuts";

/** The "g x" shortcut that goes exactly to `path` on this console, or null when it has none. */
export function navKeyHint(path: string, isGlobal = true): string | null {
  for (const [letter, target] of Object.entries(goKeysFor(isGlobal))) {
    if (target === path) return `g ${letter}`;
  }
  return null;
}

/**
 * Whether a sidebar entry is the current page: its own route, or a page
 * without an entry of its own that lives under it (a URL's detail under URLs;
 * under Overview on a per-vhost console, whose sidebar has no URLs entry). A
 * page with its own entry (the HTML cache) marks only that entry.
 */
export function isNavActive(entry: Route, currentPath: string, all: readonly Route[], isGlobal = true): boolean {
  if (currentPath === entry.path) return true;
  const current = all.find((r) => r.path === currentPath);
  // A standalone page (the visitor view) lives under no entry, whatever it names.
  if (current === undefined || current.hidden !== true || current.standalone === true) return false;
  const parent = isGlobal ? current.parent : (current.parentPerVhost ?? current.parent);
  return parent === entry.path;
}

/**
 * Where a server-rendered admin page lives for the console that is open: the
 * console's own admin path (the one its API calls use, so a renamed path and
 * the whole-server vs per-vhost console both come out right) plus the leaf.
 */
export function serverPageHref(basePath: string, leaf: string): string {
  return `${basePath.replace(/\/$/, "")}/${leaf}`;
}

// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.

/**
 * Which purge controls the console offers. The cache listing says what would
 * refuse a purge by this reader (`purge_blocked`, `purge_all_blocked`); an
 * older module leaves both out, and nothing is blocked then. A public console
 * offers its visitors no purge at all, whoever they are: it shows the command
 * to run on the server.
 */

import type { CacheStructureResponse } from "$lib/api/types";
import { ApiError } from "$lib/api/client";

/** "setting": BlockPurges refuses it. "public": the console is public, so it is done on the server. */
export type PurgeBlock = "setting" | "public";

export interface PurgeOffer {
  /** What stands in the way of purging one URL here; null: offered. */
  one: PurgeBlock | null;
  /** The same for the entire cache. */
  all: PurgeBlock | null;
}

/** The part of the cache listing that decides about purges. */
export type PurgeListing = Pick<CacheStructureResponse, "purge_enabled" | "purge_blocked" | "purge_all_blocked" | "flush_file">;

const PUBLIC_KIND = "public_console";

export function purgeOffer(listing: PurgeListing, publicByConfig: boolean): PurgeOffer {
  const blockOf = (kind: unknown): PurgeBlock | null => {
    if (typeof kind !== "string" || kind === "") return publicByConfig ? "public" : null;
    return kind === PUBLIC_KIND ? "public" : "setting";
  };
  const one = blockOf(listing.purge_blocked);
  // A per-host console is not told about the entire cache.
  return { one, all: listing.purge_all_blocked === undefined ? one : blockOf(listing.purge_all_blocked) };
}

/** Whether the console offers to purge one URL. */
export function purgeOffered(listing: PurgeListing, publicByConfig: boolean): boolean {
  return listing.purge_enabled === true && purgeOffer(listing, publicByConfig).one === null;
}

export const PURGE_BLOCK_TEXT = {
  blocked: "Purges are blocked by `BlockPurges`.",
  allBlocked: "Purging the entire cache is blocked by `BlockPurges`.",
  publicRefused: "This console is public (`PublicAdminAccess on`), so it purges only for requests made on the server itself.",
  publicNotOffered: "This console is public (`PublicAdminAccess on`), so it does not offer purging on this page.",
  runOne: "To purge a URL, run this on the server, with your URL in place of the example:",
  runAll: "To purge the entire cache, run this on the server:",
  runNote:
    "The command asks the web server directly, at this console's address. If a proxy or CDN answers that address, use " +
    "the web server's own scheme and port.",
  flushOn: "To empty the entire cache, touch `cache.flush` in the `FileCachePath` directory on the server.",
  flushNamed: "To empty the entire cache, touch the file that `CacheFlushFilename` names on the server.",
  flushOff:
    "Touching `cache.flush` does not empty the cache here: `CacheFlushFilename` names that file, so purges are recorded " +
    "in it. Remove the `CacheFlushFilename` line to turn it on.",
} as const;

/** The badge beside the page's title. */
export function purgeBadge(listing: PurgeListing): { text: string; ok: boolean } {
  if (listing.purge_enabled !== true) return { text: "Purging off", ok: false };
  const block = purgeOffer(listing, false).one;
  if (block === "setting") return { text: "Purges blocked", ok: false };
  if (block === "public") return { text: "Purging on the server only", ok: false };
  return { text: "Purging on", ok: true };
}

/**
 * How to empty the cache with a file, or why that is off; null when the module
 * does not say. With purging on the file is always cache.flush; with it off
 * CacheFlushFilename may name another.
 */
export function flushFileText(listing: PurgeListing, configText: string | null): string | null {
  const on = listing.purge_enabled === true;
  if (listing.flush_file === true) {
    return !on && /^\s*CacheFlushFilename\b.*\S/m.test(configText ?? "") ? PURGE_BLOCK_TEXT.flushNamed : PURGE_BLOCK_TEXT.flushOn;
  }
  return listing.flush_file === false && on ? PURGE_BLOCK_TEXT.flushOff : null;
}

/** Where this console is served, for the command below. */
export interface ConsoleAddress {
  /** With the colon, as in window.location. */
  protocol: string;
  /** Name and port. */
  host: string;
  /** The admin path, without a closing slash. */
  basePath: string;
  /** The module runs in IIS. */
  iis: boolean;
}

/**
 * The command that purges from the server itself: to this console's address,
 * but connected to the loopback interface. The double quotes work in every
 * shell, so nothing a shell would read inside them is let through.
 */
export function purgeCommand(at: ConsoleAddress, what: "url" | "all"): string {
  const host = /^[\w.:[\]-]+$/.test(at.host) ? at.host : "localhost";
  const path = at.basePath.replace(/[^\w.~/%-]/g, (c) => encodeURIComponent(c).replace(/[!'()*]/g, (p) => `%${p.charCodeAt(0).toString(16)}`));
  const origin = `${at.protocol}//${host}`;
  return [
    // In Windows PowerShell "curl" is another command.
    at.iis ? "curl.exe" : "curl",
    // An IPv6 address has brackets, which curl would read as a pattern.
    host.startsWith("[") ? "-g -G" : "-G",
    '-X POST -H "Content-Length: 0" -H "X-Requested-With: XMLHttpRequest" --connect-to "::127.0.0.1:"',
    `--data-urlencode "purge=${what === "all" ? "*" : `${origin}/page`}"`,
    `"${origin}${path}/cache"`,
  ].join(" ");
}

/** The sentence for a purge the server refused by its settings; null for any other failure. */
export function purgeRefusal(error: unknown): string | null {
  if (!(error instanceof ApiError) || !error.message.endsWith(": purge_blocked")) return null;
  if (error.kind === PUBLIC_KIND) return "Not purged: a public console purges only for requests made on the server itself.";
  return error.kind === "whole" ? ENTIRE_REFUSED : "Not purged: purges are blocked by BlockPurges.";
}

/** The same for a URL ending in * where only the entire cache is blocked: said without asking the server. */
export const ENTIRE_REFUSED = "Not purged: purging the entire cache is blocked by BlockPurges.";

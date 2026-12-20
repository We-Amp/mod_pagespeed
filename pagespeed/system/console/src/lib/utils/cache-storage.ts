// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.

/**
 * The Cache page's Storage view: where the cache is kept, and where the
 * module's lookups for rewrite results and page properties were answered.
 * Figures come from the cache listing (`/cache`: its `cache_files` and the
 * backend text), the module's counters and two lookup-time histograms.
 *
 * A cache file's size is what the file reports (a ring's written span), not
 * disk in use and not a fill level, so nothing relates it to the configured
 * size. Its overwrites are a state, "Has wrapped" or "Not wrapped yet": the
 * wrap count is kept under the raw counters, with no "since".
 */

import type { HistogramJson } from "$lib/api/types";
import { formatBytes, formatCount, formatShare } from "$lib/utils/format";
import { formatMicros } from "$lib/utils/html-cache-latency";
import { percentileVisible } from "$lib/utils/log-bins";

/** One cache file of the module, as the cache listing gives it. */
export interface CacheFileStats {
  path: string;
  configured_size_bytes?: number;
  reported_size_bytes?: number;
  write_buffer_wraps?: number;
}

export const STORAGE_TEXT = {
  title: "Where the cache is kept",
  columns: ["Store", "Holds", "Size the cache file reports", "Entries", "Overwrites", "Sized by"],
  optimizerStore: "The optimizer's cache file",
  optimizerHolds:
    "HTML cache: stored pages. In-place optimization: optimized files and the originals they are made from.",
  optimizerSizedBy: "the optimizer's cache size setting",
  moduleStore: (n: number) => `The module's cache file, cache path ${n}`,
  moduleHolds: "Rewrite cache: rewrite results, rewritten files and their inputs, page properties.",
  moduleSizedBy: "`FileCacheSizeKb`, under `FileCachePath`",
  shmStore: "Shared-memory metadata cache",
  shmWhere: "in front of the module's cache file",
  shmWhereExternal: "in front of the external cache",
  shmHolds: "rewrite results, page properties",
  shmSizedBy: "`DefaultSharedMemoryCacheKB`",
  shmBlocks: (percent: string) => `${percent} of blocks in use`,
  externalHolds: "Part of the rewrite cache is kept in an external cache.",
  externalSizedBy: "Outside this server. This console shows no size for it.",
  wrapped: "Has wrapped",
  notWrapped: "Not wrapped yet",
  wrappedNote: "The write position has wrapped: new entries are written over the oldest ones. That is normal for a busy server.",
  footOptimizer: "The HTML cache's pages and in-place optimized files are kept in the optimizer's cache, not under FileCachePath.",
  footSized: "The two cache files are sized separately.",
  lookupsTitle: "Where rewrite cache lookups were answered",
  lookupsHead: (total: number) =>
    `${formatCount(total)} lookups for rewrite results and page properties, whole server, since the web server started`,
  lookupColumns: ["Step", "Asked", "Lookups", "Share of all lookups", "Lookup time"],
  memory: "1. Memory",
  disk: "2. Disk",
  neither: "Found in neither",
  diskAsked: "what memory could not answer",
  lookupsNote:
    "By default the module asks memory first, then disk. Most lookups that find nothing are page properties for a page not seen " +
    "before; only a missing rewrite result is worked out again.",
  perThousand: (memory: number, disk: number, neither: number) =>
    `Of every 1,000 lookups, ${memory} were answered by memory, ${disk} by disk and ${neither} by neither. ` +
    "Disk is asked only for what memory could not answer, so it answers few. That is normal.",
} as const;

/** The state of a cache file's write position; null when the file does not say. */
export function overwritesText(wraps: number | undefined): string | null {
  if (wraps === undefined || !Number.isFinite(wraps) || wraps < 0) return null;
  return wraps > 0 ? STORAGE_TEXT.wrapped : STORAGE_TEXT.notWrapped;
}

/** The shared-memory cache's own lines in the backend text (whole-server console only). */
export interface ShmUse {
  entries: number | null;
  blocksPercent: number | null;
}

/** The first shared-memory metadata cache's "Entries used" and "Blocks used", from the backend text. */
export function shmUse(backend: string): ShmUse | null {
  const start = backend.indexOf("Shared memory metadata cache '");
  if (start < 0) return null;
  const next = backend.indexOf("\nCyclone cache '", start);
  const block = backend.slice(start, next < 0 ? undefined : next);
  const entries = block.match(/^Entries used: (\d+)/m);
  const blocks = block.match(/^Blocks used: \d+ \(([\d.]+)%\)/m);
  if (!entries && !blocks) return null;
  return { entries: entries ? Number(entries[1]) : null, blocksPercent: blocks ? Number(blocks[1]) : null };
}

/** "Current entries" of each Cyclone cache file in the backend text, by its path. */
export function cycloneEntries(backend: string): Map<string, number> {
  const out = new Map<string, number>();
  const head = /^Cyclone cache '(.*)' statistics:$/gm;
  const starts = [...backend.matchAll(head)];
  starts.forEach((m, i) => {
    // A file's block runs to the next blank line.
    const from = (m.index ?? 0) + m[0].length;
    const blank = backend.indexOf("\n\n", from);
    const end = i + 1 < starts.length ? Math.min(starts[i + 1].index ?? backend.length, blank < 0 ? Infinity : blank) : blank < 0 ? backend.length : blank;
    const entries = backend.slice(from, end).match(/^Current entries: (\d+)/m);
    if (entries) out.set(m[1], Number(entries[1]));
  });
  return out;
}

/** The external cache the module's configuration names, if any. */
export function externalCache(configText: string | null): "memcached" | "Redis" | null {
  if (configText === null) return null;
  if (/^\s*MemcachedServers \(ams\)\s+\S/m.test(configText)) return "memcached";
  if (/^\s*RedisServer \(rds\)\s+\S/m.test(configText)) return "Redis";
  return null;
}

/** In-place optimization is on in the configuration text. */
export function inPlaceOn(configText: string | null): boolean {
  if (configText === null) return false;
  const m = configText.match(/^\s*InPlaceResourceOptimization \(ipro\)\s+(\S+)/m);
  return m !== null && m[1] !== "off" && m[1] !== "false";
}

export interface StorageRow {
  id: "optimizer" | "module" | "shm" | "external";
  store: string;
  /** A second line under the store's name (a path, or where it sits). */
  storeNote: string | null;
  holds: string;
  size: string;
  entries: string;
  /** "" for a store with no write position to report. */
  overwrites: string;
  /** May carry `code` spans. */
  sizedBy: string;
}

export interface StorageInput {
  /** The optimizer's cache: entries and size bytes; null with no optimizer configured or no answer. */
  optimizer: { entries: number | null; sizeBytes: number | null } | null;
  noOptimizer: boolean;
  files: readonly CacheFileStats[];
  backend: string;
  configText: string | null;
  /** The console is public by configuration: a cache path is its number only. */
  publicByConfig: boolean;
}

const cell = (n: number | null | undefined, f: (x: number) => string) =>
  n === null || n === undefined || !Number.isFinite(n) ? "" : f(n);

/** The rows of "Where the cache is kept", in order. */
export function storageRows(input: StorageInput): StorageRow[] {
  const rows: StorageRow[] = [];
  if (!input.noOptimizer) {
    rows.push({
      id: "optimizer",
      store: STORAGE_TEXT.optimizerStore,
      storeNote: null,
      holds: STORAGE_TEXT.optimizerHolds,
      size: cell(input.optimizer?.sizeBytes, formatBytes),
      entries: cell(input.optimizer?.entries, formatCount),
      overwrites: "",
      sizedBy: STORAGE_TEXT.optimizerSizedBy,
    });
  }
  const entries = cycloneEntries(input.backend);
  input.files.forEach((f, i) => {
    rows.push({
      id: "module",
      store: STORAGE_TEXT.moduleStore(i + 1),
      storeNote: input.publicByConfig ? null : f.path,
      holds: STORAGE_TEXT.moduleHolds,
      size: cell(f.reported_size_bytes, formatBytes),
      entries: cell(entries.get(f.path), formatCount),
      overwrites: overwritesText(f.write_buffer_wraps) ?? "",
      sizedBy: STORAGE_TEXT.moduleSizedBy,
    });
  });
  const shm = shmUse(input.backend);
  // With memcached or Redis, the second level behind shared memory is the external cache.
  const external = externalCache(input.configText);
  if (shm !== null) {
    rows.push({
      id: "shm",
      store: STORAGE_TEXT.shmStore,
      storeNote: external === null ? STORAGE_TEXT.shmWhere : STORAGE_TEXT.shmWhereExternal,
      holds: STORAGE_TEXT.shmHolds,
      size: shm.blocksPercent === null ? "" : STORAGE_TEXT.shmBlocks(formatShare(shm.blocksPercent)),
      entries: cell(shm.entries, formatCount),
      overwrites: "",
      sizedBy: STORAGE_TEXT.shmSizedBy,
    });
  }
  if (external !== null) {
    rows.push({
      id: "external",
      store: external,
      storeNote: null,
      holds: STORAGE_TEXT.externalHolds,
      size: "",
      entries: "",
      overwrites: "",
      sizedBy: STORAGE_TEXT.externalSizedBy,
    });
  }
  return rows;
}

/** One step of the lookups table. */
export interface LookupStep {
  id: "memory" | "disk" | "neither";
  step: string;
  asked: number | null;
  lookups: number;
  share: string;
  /** The lookup time cell; "" where there is none. */
  time: string;
  /** The time cell names two percentiles: it links to Histograms. */
  timeLinks: boolean;
}

export interface LookupView {
  total: number;
  steps: LookupStep[];
  /** Shares of the total, for the bar, 0 to 100. */
  parts: { id: LookupStep["id"]; percent: number }[];
  perThousand: string;
}

/** The histograms the lookup times come from, in one /histograms?names= read. */
export const LOOKUP_HISTOGRAMS = ["shm_cache_hit_latency_us", "file_cache_small_hit_latency_us"] as const;

/**
 * A lookup time cell: the median alone ("typically N") only when p90 is
 * under ten times the median; otherwise both, so a distribution with more
 * than one hump is not read from its median. Percentiles follow the
 * console's sample rule (p50 from 20 samples, p90 from 100).
 */
export function lookupTime(h: HistogramJson | undefined): { text: string; links: boolean } {
  if (h === undefined || h.median === null || !percentileVisible(50, h.count)) return { text: "", links: false };
  const p50 = h.median;
  const p90 = h.p90 !== null && percentileVisible(90, h.count) ? h.p90 : null;
  if (p90 !== null && p90 >= 10 * p50) {
    return { text: `half under ${formatMicros(p50)}, nine in ten under ${formatMicros(p90)}`, links: true };
  }
  return { text: `typically ${formatMicros(p50)}`, links: false };
}

const num = (v: Record<string, unknown>, k: string): number => {
  const x = v[k];
  return typeof x === "number" && Number.isFinite(x) && x > 0 ? x : 0;
};

/**
 * Memory first, then disk: the shared-memory layer's hits and misses, and the
 * small-tier file layer's. Drawn only when memory's misses equal disk's
 * lookups within 1% (the two layers then count the same lookups); null
 * otherwise, and with no lookups (a per-host console, where the
 * shared-memory counters are not kept).
 */
export function lookupView(vars: Record<string, unknown>, histograms: readonly HistogramJson[] | null): LookupView | null {
  const memHits = num(vars, "shm_cache_hits");
  const memMisses = num(vars, "shm_cache_misses");
  const diskHits = num(vars, "file_cache_small_hits");
  const diskMisses = num(vars, "file_cache_small_misses");
  const total = memHits + memMisses;
  const diskAsked = diskHits + diskMisses;
  if (total === 0 || memMisses === 0 || diskAsked === 0) return null;
  if (Math.abs(memMisses - diskAsked) > 0.01 * memMisses) return null;
  // The three answers' own sum: memory's misses and disk's lookups may differ by up to 1%.
  const answered = memHits + diskHits + diskMisses;
  const pct = (n: number) => (100 * n) / answered;
  const hist = (name: string) => histograms?.find((h) => h.name === name);
  const memTime = lookupTime(hist(LOOKUP_HISTOGRAMS[0]));
  const diskTime = lookupTime(hist(LOOKUP_HISTOGRAMS[1]));
  // Per 1,000, rounded so the three add up to 1,000; the shares are the same tenths of a percent, so they add up to 100%.
  const raw = [memHits, diskHits, diskMisses].map((n) => (1000 * n) / answered);
  const per = raw.map(Math.floor);
  const order = raw.map((r, i) => [r - Math.floor(r), i] as const).sort((a, b) => b[0] - a[0]);
  const missing = 1000 - per.reduce((a, b) => a + b, 0);
  for (let k = 0; k < missing; k++) per[order[k][1]] += 1;
  // A step with lookups that rounds to nothing says "under 0.1%", never 0.
  const share = (n: number, i: number) => formatShare(per[i] === 0 && n > 0 ? pct(n) : per[i] / 10, 1);
  const steps: LookupStep[] = [
    { id: "memory", step: STORAGE_TEXT.memory, asked: total, lookups: memHits, share: share(memHits, 0), time: memTime.text, timeLinks: memTime.links },
    { id: "disk", step: STORAGE_TEXT.disk, asked: memMisses, lookups: diskHits, share: share(diskHits, 1), time: diskTime.text, timeLinks: diskTime.links },
    { id: "neither", step: STORAGE_TEXT.neither, asked: null, lookups: diskMisses, share: share(diskMisses, 2), time: "", timeLinks: false },
  ];
  return {
    total,
    steps,
    parts: steps.map((s) => ({ id: s.id, percent: pct(s.lookups) })),
    perThousand: STORAGE_TEXT.perThousand(per[0], per[1], per[2]),
  };
}

/** The no-optimizer line, the Summary's wording (Storage puts it above its table). */
export const NO_OPTIMIZER_TEXT = {
  line: "No optimizer is configured on this server, so the HTML cache and the optimizer's cache are not in use.",
  inPlace:
    "In-place optimization runs in the module here: its files are kept in the rewrite cache and counted in " +
    "'Rewritten files and their inputs'.",
} as const;

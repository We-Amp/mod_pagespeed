// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.

import { describe, expect, it } from "vitest";
import type { HistogramJson } from "$lib/api/types";
import {
  STORAGE_TEXT,
  cycloneEntries,
  externalCache,
  lookupTime,
  lookupView,
  memoryNotUsable,
  overwritesText,
  shmUse,
  storageRows,
} from "./cache-storage";

const BACKEND = [
  "",
  "Shared memory metadata cache '/cache/site-a' statistics:",
  "Total get operations: 914317",
  "  hits: 844435 (92.36%)",
  "Entries used: 5453 (1.91%)",
  "Blocks used: 39436 (15.06%)",
  "",
  "Cyclone cache '/cache/one' statistics:",
  "Scope: hit, read and eviction counts are for this server process since it started",
  "Current entries: 65175",
  "Current size bytes: 524288000",
  "Write buffer wraps: 26",
  "",
  "Cyclone cache '/cache/two' statistics:",
  "Current entries: 9604",
  "Write buffer wraps: 0",
].join("\n");

const FILES = [
  { path: "/cache/one", configured_size_bytes: 1_073_741_824, reported_size_bytes: 524_288_000, write_buffer_wraps: 26 },
  { path: "/cache/two", configured_size_bytes: 1_073_741_824, reported_size_bytes: 471_859_200, write_buffer_wraps: 0 },
];

function hist(name: string, count: number, median: number | null, p90: number | null): HistogramJson {
  return { name, count, avg: null, stddev: null, min: null, median, max: null, p90, p95: null, p99: null, buckets: [] };
}

describe("Storage: where the cache is kept", () => {
  it("one row per store: the optimizer's file, each module cache path, shared memory", () => {
    const rows = storageRows({
      optimizer: { entries: 1379, sizeBytes: 243_000_000 },
      noOptimizer: false,
      files: FILES,
      backend: BACKEND,
      configText: "",
      publicByConfig: false,
    });
    expect(rows.map((r) => r.store)).toEqual([
      "The optimizer's cache file",
      "The module's cache file, cache path 1",
      "The module's cache file, cache path 2",
      "Shared-memory metadata cache",
    ]);
    // The optimizer's file has no write position to report: empty, never "0".
    expect(rows[0].overwrites).toBe("");
    // The optimizer's count is its store's objects (copies and records), not the URLs in its index.
    expect(rows[0].entries).toBe("1,379 stored objects");
    expect(rows[0].entries).not.toMatch(/URL/);
    expect(rows[1]).toMatchObject({ storeNote: "/cache/one", entries: "65,175", overwrites: "Has wrapped" });
    // The configured size beside the reported one: a file that has wrapped can report less.
    expect(rows[1].size).toBe("500 MB of 1.00 GB configured");
    expect(rows[2]).toMatchObject({ storeNote: "/cache/two", entries: "9,604", overwrites: "Not wrapped yet" });
    // Shared memory: a current value, its share of blocks in use.
    expect(rows[3]).toMatchObject({ size: "15% of blocks in use", entries: "5,453", sizedBy: "`DefaultSharedMemoryCacheKB`" });
    expect(rows[1].sizedBy).toBe("`FileCacheSizeKb`, under `FileCachePath`");
  });

  it("each cache file's entries come from its own row, even where a public console shortens every path alike", () => {
    const shortened = [
      "Cyclone cache '…/cyclone.dat' statistics:",
      "Current entries: 65175",
      "",
      "Cyclone cache '…/cyclone.dat' statistics:",
      "Current entries: 9604",
    ].join("\n");
    const files = [
      { ...FILES[0], path: "…/cyclone.dat", current_entries: 65175 },
      { ...FILES[1], path: "…/cyclone.dat", current_entries: 9604 },
    ];
    const rows = storageRows({ optimizer: null, noOptimizer: true, files, backend: shortened, configText: "", publicByConfig: true });
    expect(rows.map((r) => r.entries)).toEqual(["65,175", "9,604"]);
    // A module that gives no count on the row: paths that do not tell the files apart give no figure, never another file's.
    const older = files.map(({ current_entries: _, ...f }) => f);
    const rowsOlder = storageRows({ optimizer: null, noOptimizer: true, files: older, backend: shortened, configText: "", publicByConfig: true });
    expect(rowsOlder.map((r) => r.entries)).toEqual(["", ""]);
  });

  it("a console public by configuration shows a cache path by its number, never the path", () => {
    const rows = storageRows({ optimizer: null, noOptimizer: false, files: FILES, backend: "", configText: null, publicByConfig: true });
    for (const r of rows) expect(r.storeNote ?? "").not.toContain("/cache/");
    expect(rows[1].store).toBe("The module's cache file, cache path 1");
  });

  it("no optimizer configured: no row for the optimizer's cache file", () => {
    const rows = storageRows({ optimizer: null, noOptimizer: true, files: FILES.slice(0, 1), backend: "", configText: "", publicByConfig: false });
    expect(rows.map((r) => r.id)).toEqual(["module"]);
    expect(JSON.stringify(rows)).not.toMatch(/optimizer's cache file|stored page|optimized files/);
  });

  it("an external cache in the configuration adds its row, with no size", () => {
    const memcached = storageRows({
      optimizer: null,
      noOptimizer: true,
      files: [],
      backend: "",
      configText: "Options\n  MemcachedServers (ams)   cache-a.test:11211\n",
      publicByConfig: false,
    });
    expect(memcached).toEqual([
      expect.objectContaining({ id: "external", store: "memcached", holds: STORAGE_TEXT.externalHolds, size: "", sizedBy: STORAGE_TEXT.externalSizedBy }),
    ]);
    // Shared memory sits in front of the external cache then, not the module's cache file.
    const both = storageRows({
      optimizer: null,
      noOptimizer: true,
      files: [],
      backend: BACKEND,
      configText: "Options\n  MemcachedServers (ams)   cache-a.test:11211\n",
      publicByConfig: false,
    });
    expect(both.find((r) => r.id === "shm")?.storeNote).toBe("in front of the external cache");
    expect(storageRows({ optimizer: null, noOptimizer: true, files: [], backend: BACKEND, configText: "", publicByConfig: false }).find((r) => r.id === "shm")?.storeNote).toBe(
      "in front of the module's cache file",
    );
    expect(externalCache("  RedisServer (rds)   redis-a.test:6379\n")).toBe("Redis");
    expect(externalCache("")).toBeNull();
  });

  it("reads the backend text: shared memory's lines and each file's entries", () => {
    expect(shmUse(BACKEND)).toEqual({ entries: 5453, blocksPercent: 15.06, gets: 914317, hits: 844435 });
    expect(shmUse("Cyclone cache '/x' statistics:\nCurrent entries: 3\n")).toBeNull();
    expect([...cycloneEntries(BACKEND)]).toEqual([
      ["/cache/one", 65175],
      ["/cache/two", 9604],
    ]);
  });

  it("overwrites are a state, never a count or an eviction", () => {
    expect(overwritesText(26)).toBe("Has wrapped");
    expect(overwritesText(0)).toBe("Not wrapped yet");
    expect(overwritesText(undefined)).toBeNull();
  });
});

describe("Storage: where rewrite cache lookups were answered", () => {
  const VARS = { shm_cache_hits: 835_011, shm_cache_misses: 78_235, file_cache_small_hits: 4_546, file_cache_small_misses: 73_689 };

  it("memory, then disk, then neither: shares of all lookups that add up to 100%", () => {
    const v = lookupView(VARS, null)!;
    expect(v.total).toBe(913_246);
    expect(v.steps.map((s) => [s.step, s.asked, s.lookups, s.share])).toEqual([
      ["1. Memory", 913_246, 835_011, "91.4%"],
      ["2. Disk", 78_235, 4_546, "0.5%"],
      ["Found in neither", null, 73_689, "8.1%"],
    ]);
    expect(v.parts.reduce((a, p) => a + p.percent, 0)).toBeCloseTo(100, 6);
    expect(v.perThousand).toBe(
      "Of every 1,000 lookups, 914 were answered by memory, 5 by disk and 81 by neither. Disk is asked only for what memory could not answer, so it answers few. That is normal.",
    );
    expect(STORAGE_TEXT.lookupsHead(v.total)).toBe(
      "913,246 lookups for rewrite results and page properties in the metadata cache, whole server, since the web server started or reloaded. " +
        "File lookups in the HTTP cache are counted apart, in the Summary's 'Rewritten files and their inputs'.",
    );
  });

  it("the shares add up to 100% when memory's misses and disk's lookups differ a little", () => {
    // 1% apart: shares over the total would add up to 100.1%.
    const v = lookupView({ shm_cache_hits: 900, shm_cache_misses: 100, file_cache_small_hits: 50, file_cache_small_misses: 51 }, null)!;
    const shares = v.steps.map((s) => Number.parseFloat(s.share));
    expect(shares.reduce((a, b) => a + b, 0)).toBeCloseTo(100, 6);
    expect(v.parts.reduce((a, p) => a + p.percent, 0)).toBeCloseTo(100, 6);
  });

  it("is drawn only when memory's misses are disk's lookups within 1%; zeros hide it", () => {
    expect(lookupView({ ...VARS, file_cache_small_misses: 73_689 + 700 }, null)).not.toBeNull();
    expect(lookupView({ ...VARS, file_cache_small_misses: 73_689 + 900 }, null)).toBeNull();
    // A per-host console keeps no shared-memory counters of its own.
    expect(lookupView({ file_cache_small_hits: 4_546, file_cache_small_misses: 73_689 }, null)).toBeNull();
    expect(lookupView({}, null)).toBeNull();
  });

  it("the lookup time: the median alone for one hump, both percentiles for a spread-out one", () => {
    // One hump: p90 under ten times the median.
    expect(lookupTime(hist("shm_cache_hit_latency_us", 836_000, 13.2, 57))).toEqual({ text: "typically 13.2 µs", links: false });
    // Three humps (30 µs, 1 ms, 30 ms): the median falls in a trough and would mislead alone.
    expect(lookupTime(hist("file_cache_small_hit_latency_us", 4_546, 763, 30_400))).toEqual({
      text: "half under 763 µs, nine in ten under 30.4 ms",
      links: true,
    });
    // Too few samples: no figure.
    expect(lookupTime(hist("x", 10, 763, 30_400)).text).toBe("");
    // p90 not yet shown (under 100 samples): the median alone.
    expect(lookupTime(hist("x", 50, 763, 30_400))).toEqual({ text: "typically 763 µs", links: false });
  });
});

describe("memoryNotUsable", () => {
  it("the shared-memory cache's own hits less the module's, when both count the same lookups", () => {
    // 200,000 lookups; the cache's block says 182,000 hits, the module 180,000.
    const backend = "Shared memory metadata cache '/c' statistics:\nTotal get operations: 200000\n  hits: 182000 (91.00%)\nEntries used: 1 (0.01%)\n";
    const vars = { shm_cache_hits: 180_000, shm_cache_misses: 20_000 };
    expect(memoryNotUsable(vars, backend)).toEqual({ count: 2_000, exact: true });
    expect(STORAGE_TEXT.notUsable(2_000)).toBe(
      "Found in memory but not usable: 2,000. The raw counters below count these as hits, so their memory share is higher.",
    );
    // Read a moment apart on a busy server: a few lookups between them, said as "about".
    expect(memoryNotUsable({ ...vars, shm_cache_misses: 19_900 }, backend)).toEqual({ count: 2_000, exact: false });
    // The gap is measured against the count shown: within a tenth of it, "about"; more, nothing.
    expect(memoryNotUsable({ ...vars, shm_cache_misses: 20_000 - 200 }, backend)).toEqual({ count: 2_000, exact: false });
    expect(memoryNotUsable({ ...vars, shm_cache_misses: 20_000 - 201 }, backend)).toBeNull();
    // A true count of 0 with a small gap between the reads is never "about 300".
    const zero = "Shared memory metadata cache '/c' statistics:\nTotal get operations: 200300\n  hits: 180300 (90.01%)\n";
    expect(memoryNotUsable({ shm_cache_hits: 180_000, shm_cache_misses: 20_000 }, zero)).toBeNull();
    expect(STORAGE_TEXT.notUsable(2_000, false)).toContain("not usable: about 2,000.");
    // Different lookups (another process's block, a reset): nothing said.
    expect(memoryNotUsable({ ...vars, shm_cache_misses: 10_000 }, backend)).toBeNull();
    expect(memoryNotUsable({ ...vars, shm_cache_hits: 182_000, shm_cache_misses: 18_000 }, backend)).toBeNull();
    expect(memoryNotUsable(vars, "")).toBeNull();
  });
});

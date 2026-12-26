// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.

// The module's saving split by virtual host: the savings_by_host admin
// page. It answers, per host, the six counters behind "Saved by the module"
// (the original and sent bytes of the images, stylesheets and scripts the
// module rewrote), largest first, with the rest added up under "other". A
// module without per-host statistics, or on a server that does not name
// its hosts, answers {"per_host":false}; an older module has no such page
// (404). Both mean: no split, and so does an answer with fewer than two
// named rows: one host is the whole figure, not a split of it.

import { ApiError, isUnavailable } from "$lib/api/client";
import type { SavingsByHostResponse } from "$lib/api/types";
import { figure, type DeliveredFigure } from "./delivered";
import { formatShare } from "./format";
import { normalizeLensHost } from "./host-lens";

const TYPES = ["image", "css", "javascript"] as const;

export interface ModuleHostRow {
  host: string;
  /** The three types added up: sizes before compression, as "Saved by the module" counts them. */
  total: DeliveredFigure;
}

export interface ModuleHostSplit {
  hosts: ModuleHostRow[];
  /** The hosts past the page's limit, added up; null when there are none. */
  other: { hosts: number; total: DeliveredFigure } | null;
  /** All rows added up. */
  total: DeliveredFigure;
}

const bytes = (v: unknown): number => (typeof v === "number" && Number.isFinite(v) && v >= 0 ? v : 0);

function totalOf(row: Record<string, unknown>): DeliveredFigure {
  let original = 0;
  let sent = 0;
  for (const t of TYPES) {
    original += bytes(row[`${t}_served_original_bytes`]);
    sent += bytes(row[`${t}_served_optimized_bytes`]);
  }
  return figure(original, sent);
}

/** A split names at least this many hosts; fewer is not a split. */
export const MIN_SPLIT_HOSTS = 2;

/** The split, or null where the module gives none (per-host statistics off, fewer than two named rows, or an answer that is not one). */
export function moduleHostSplit(raw: SavingsByHostResponse | null | undefined): ModuleHostSplit | null {
  if (raw === null || raw === undefined || typeof raw !== "object" || raw.per_host !== true || !Array.isArray(raw.hosts)) return null;
  const hosts: ModuleHostRow[] = [];
  for (const h of raw.hosts) {
    if (h === null || typeof h !== "object" || typeof h.host !== "string" || h.host === "") continue;
    hosts.push({ host: h.host, total: totalOf(h as unknown as Record<string, unknown>) });
  }
  if (hosts.length < MIN_SPLIT_HOSTS) return null;
  const o = raw.other;
  const otherCount = o !== null && typeof o === "object" && typeof o.hosts === "number" && Number.isInteger(o.hosts) && o.hosts > 0 ? o.hosts : 0;
  const other = otherCount > 0 ? { hosts: otherCount, total: totalOf(o as unknown as Record<string, unknown>) } : null;
  const all = [...hosts.map((h) => h.total), ...(other ? [other.total] : [])];
  const total = figure(
    all.reduce((s, f) => s + f.original, 0),
    all.reduce((s, f) => s + f.sent, 0),
  );
  return { hosts, other, total };
}

/**
 * One host's row of the split, named as the host filter names it, or null
 * when it is not listed by name. Hosts are compared as the filter compares
 * them (normalizeLensHost: lower case, no port), so a host the module names
 * with a port ("www.example.test:8080") matches, and the rows of one host on
 * two ports are added up.
 */
export function moduleHostRow(split: ModuleHostSplit | null, host: string | null): ModuleHostRow | null {
  if (split === null || host === null) return null;
  const want = normalizeLensHost(host);
  if (want === null) return null;
  const rows = split.hosts.filter((h) => normalizeLensHost(h.host) === want);
  if (rows.length === 0) return null;
  return {
    host: want,
    total: figure(
      rows.reduce((s, h) => s + h.total.original, 0),
      rows.reduce((s, h) => s + h.total.sent, 0),
    ),
  };
}

/** A host holds at least this share of the module's saving to be named as most of it. */
export const DOMINANT_SHARE = 0.75;

/** The one host behind most of a figure, and its share in the console's one form ("83%", "over 99%"). */
export interface MostlyHost {
  host: string;
  share: string;
}

/**
 * The host that saved most of `whole`, the whole server's figure the line
 * stands under, where it holds at least DOMINANT_SHARE of it; null
 * otherwise. The share is of that figure, not of the listed hosts: a host
 * without statistics of its own (Apache's main server, a host with them
 * off) is in the figure but not in the split. `whole` is the figure as it
 * is shown now, never the one read with the split: after a burst from
 * another host the split's top host no longer holds most of it, and the
 * line must not name it until a new split says so.
 */
export function mostlyOf(split: ModuleHostSplit | null, whole: DeliveredFigure | null): MostlyHost | null {
  if (split === null || split.hosts.length === 0 || whole === null || !(whole.saved > 0)) return null;
  const top = split.hosts.reduce((a, b) => (b.total.saved > a.total.saved ? b : a));
  const share = top.total.saved / whole.saved;
  if (!(share >= DOMINANT_SHARE)) return null;
  // The split is read apart from the figure, so a host can come out at or past all of it: never "100%".
  return { host: top.host, share: formatShare(Math.min(share * 100, 99.9)) };
}

/** "mostly www.example.test (83%)" for the host mostlyOf names; null for none. */
export function mostlyText(m: MostlyHost | null): string | null {
  return m === null ? null : `mostly ${m.host} (${m.share})`;
}

/** The part of the whole figure outside the split is a row of its own from this share of the originals. */
export const NOT_SPLIT_MIN_SHARE = 0.05;

/**
 * The part of `whole` that no listed host or "other" accounts for (hosts
 * without statistics of their own), or null where it is under
 * NOT_SPLIT_MIN_SHARE of the originals. `whole` is the figure read with the
 * split (ModuleHostSplitReader.base), not a newer one: the split is read at
 * most once a minute, and a burst after it is no gap in it.
 */
export function notSplitRemainder(split: ModuleHostSplit | null, whole: DeliveredFigure | null): DeliveredFigure | null {
  if (split === null || whole === null || !(whole.original > 0)) return null;
  const original = whole.original - split.total.original;
  const sent = whole.sent - split.total.sent;
  if (original < 0 || sent < 0 || original / whole.original < NOT_SPLIT_MIN_SHARE) return null;
  return figure(original, sent);
}

/** The name a public console shows for a host named by an internal address, which it does not show. */
export const MASKED_HOST = "[internal address]";
/** What that name means, under a split that lists it. */
export const MASKED_HOST_NOTE = `${MASKED_HOST}: a host named by an internal address, which a public console does not show.`;

/** At most one read a minute: the split moves with traffic, not with every poll. */
export const SPLIT_READ_MS = 60_000;
/** The figure has grown past the one read with the split by more than this share: read the split again sooner. */
export const SPLIT_REREAD_GROWTH = 0.05;
/** The sooner read is still no more often than this. */
export const SPLIT_REREAD_MIN_MS = 15_000;

/**
 * Reads the split no more often than every SPLIT_READ_MS, or every
 * SPLIT_REREAD_MIN_MS while the figure has grown more than
 * SPLIT_REREAD_GROWTH past the one read with the split (a burst). A failed
 * read does not move the base, so a sooner read that keeps failing backs
 * off: 15 s, 30 s, 60 s, then SPLIT_READ_MS; a good read starts it at 15 s
 * again. A figure smaller than the base means the web server started over:
 * the split is dropped at once and read again; until a read answers there
 * is none. A module without the page (404, or the page turned off) is not
 * asked again; a failed read keeps the last answer. `split` is null while
 * there is none; `base` is the whole figure passed with the read that gave
 * it.
 */
export class ModuleHostSplitReader {
  split: ModuleHostSplit | null = null;
  /**
   * The whole figure as the caller read it right before the split: what the
   * split's remainder (notSplitRemainder) is set against. The figure is read
   * every few seconds and the split far less often, so against a newer
   * figure a burst in between would read as a gap in the split. The share of
   * the top host (mostlyOf) is of the current figure instead.
   */
  base: DeliveredFigure | null = null;
  private readAt = -Infinity;
  private absent = false;
  /** Failed reads in a row since the last good one: the sooner read backs off by them. */
  private failures = 0;
  /** Splits dropped so far: a read that started before the last drop is of the counters before it. */
  private drops = 0;
  constructor(
    private readonly read: () => Promise<SavingsByHostResponse>,
    private readonly now: () => number = Date.now,
  ) {}

  async refresh(base: DeliveredFigure | null = null): Promise<ModuleHostSplit | null> {
    if (this.absent) return this.split;
    // The figure shrank: the web server started over and the split is of the counters before it.
    // Dropped at once, before the read, so no host from before the start is named; read again now.
    if (base !== null && this.base !== null && base.original < this.base.original) {
      this.split = null;
      this.base = null;
      this.readAt = -Infinity;
      this.drops++;
    }
    const since = this.now() - this.readAt;
    const grown = base !== null && this.base !== null && base.original > this.base.original * (1 + SPLIT_REREAD_GROWTH);
    const sooner = Math.min(SPLIT_REREAD_MIN_MS * 2 ** this.failures, SPLIT_READ_MS);
    if (since < SPLIT_READ_MS && !(grown && since >= sooner)) return this.split;
    this.readAt = this.now();
    const drops = this.drops;
    try {
      const split = moduleHostSplit(await this.read());
      // A slow read from before a restart answered after it: its split would bring the old hosts back.
      if (drops !== this.drops) return this.split;
      this.split = split;
      this.base = base;
      this.failures = 0;
    } catch (e) {
      this.failures++;
      if (isUnavailable(e) || (e instanceof ApiError && e.status === 404)) {
        this.absent = true;
        this.split = null;
      }
    }
    return this.split;
  }
}

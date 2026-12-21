// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.

/**
 * What the optimizer did, declined and failed at, from its statistics read
 * (GET /v1/daemon/stats, the optimizer's own /v1/stats). Every field is
 * optional: an older optimizer omits some, and a missing field hides its row
 * rather than showing a zero. The optimizer is untrusted, so anything that is
 * not a finite, non-negative number counts as missing.
 *
 * Each row says what its counter counts in the optimizer: the per-type
 * counts are optimized copies written to the cache, not jobs, and the time
 * beside them is the time spent on every notification of that type,
 * including those that wrote nothing.
 */

import type { DaemonStatsResponse } from "$lib/api/types";
import { formatCount, formatDuration, formatSig } from "./format";

/** A finite, non-negative number from an untrusted field, else null. */
export function counterValue(value: unknown): number | null {
  return typeof value === "number" && Number.isFinite(value) && value >= 0 ? value : null;
}

function at(root: unknown, ...path: string[]): unknown {
  let node: unknown = root;
  for (const key of path) {
    if (node === null || typeof node !== "object" || Array.isArray(node)) return undefined;
    node = (node as Record<string, unknown>)[key];
  }
  return node;
}

/** A total of microseconds as a reader says it: "340 ms" under a second, else "41 min 9 s". */
export function formatMicros(us: number): string {
  if (us < 1_000_000) return `${formatCount(Math.round(us / 1000))} ms`;
  return formatDuration(us / 1_000_000);
}

/** A job time in milliseconds: "120 ms", "1.5 s", "2 min 5 s". */
export function formatJobMs(ms: number): string {
  if (ms < 1000) return `${formatCount(Math.round(ms))} ms`;
  if (ms < 60_000) return `${formatSig(ms / 1000, 2)} s`;
  return formatDuration(ms / 1000);
}

export interface WorkByType {
  key: "html" | "css" | "js" | "image";
  label: string;
  /** Optimized copies of this type written to the cache. */
  written: number | null;
  /** Total time spent on notifications of this type, written or not; null when not reported. */
  timeUs: number | null;
}

/** Under the table: what the HTML row counts, so it is not read as the HTML cache's stored pages. */
export const WORK_HTML_NOTE =
  "HTML pages rewritten counts pages the optimizer rewrote. Pages the HTML cache stored as the origin sent them are not optimized copies; the HTML cache page counts them.";

export interface CountRow {
  key: string;
  label: string;
  value: number;
}

export interface WorkView {
  byType: WorkByType[];
  /** Images written, per output format, in a fixed order; formats not reported are left out. */
  formats: CountRow[];
  declined: CountRow[];
  trouble: CountRow[];
}

const TYPES: ReadonlyArray<{ key: WorkByType["key"]; label: string }> = [
  // Pages the optimizer rewrote, not pages the HTML cache stored as the origin sent them (WORK_HTML_NOTE).
  { key: "html", label: "HTML pages rewritten" },
  { key: "css", label: "CSS" },
  { key: "js", label: "JavaScript" },
  { key: "image", label: "Images" },
];

const FORMATS: ReadonlyArray<{ key: string; label: string }> = [
  { key: "webp", label: "WebP" },
  { key: "avif", label: "AVIF" },
  { key: "jpeg", label: "JPEG" },
  { key: "png", label: "PNG" },
];

/** Declined work: each row is a decision the optimizer took, not a fault. */
const DECLINED: ReadonlyArray<{ key: string; label: string; path: string[] }> = [
  { key: "size-webp", label: "WebP copies not kept: not smaller than the original", path: ["image_size_refused", "webp"] },
  { key: "size-avif", label: "AVIF copies not kept: not smaller than the original", path: ["image_size_refused", "avif"] },
  { key: "no-savings", label: "Image copies not kept: no smaller than the source", path: ["image_no_savings_skipped"] },
  { key: "quality", label: "Image copies refused by the quality check", path: ["ssimulacra2", "declines"] },
  { key: "fenced", label: "Writes dropped because the URL was purged meanwhile", path: ["alternates", "writes_fenced"] },
  { key: "cookie", label: "Fetched answers not shared: they set a cookie", path: ["subresource_refusals", "cookie"] },
  { key: "no-store", label: "Fetched answers not shared: marked no-store", path: ["subresource_refusals", "no_store"] },
  { key: "private", label: "Fetched answers not shared: marked private", path: ["subresource_refusals", "private"] },
  { key: "vary", label: "Fetched answers not shared: a Vary header a shared copy cannot follow", path: ["subresource_refusals", "vary"] },
];

/** Faults: counted since the optimizer started. */
const TROUBLE: ReadonlyArray<{ key: string; label: string; path: string[] }> = [
  { key: "read-failures", label: "Cache reads that failed after every retry", path: ["cache_read_failures"] },
  { key: "write-failures", label: "Cache writes that failed", path: ["alternates", "write_failures"] },
  { key: "rejected-version", label: "Module messages refused: a different version", path: ["notifications", "rejected_version"] },
  { key: "rejected-malformed", label: "Module messages refused: damaged or cut short", path: ["notifications", "rejected_malformed"] },
  { key: "rejected-sentinel", label: "Module messages refused: a reserved entry type", path: ["notifications", "rejected_sentinel"] },
  { key: "rejected-option-context", label: "Module messages refused: settings that did not validate", path: ["notifications", "rejected_option_context"] },
  { key: "rejected-empty-site", label: "Module messages refused: no site named", path: ["notifications", "rejected_empty_site"] },
  { key: "rejected-hostname", label: "Module messages refused: not a valid host name", path: ["notifications", "rejected_hostname"] },
  { key: "rejected-module-render", label: "Module messages refused: page work the module may not ask for", path: ["notifications", "rejected_module_render"] },
  { key: "browser-crashes", label: "Browser crashes", path: ["browser", "chrome_crashes"] },
];

function rows(stats: DaemonStatsResponse, table: ReadonlyArray<{ key: string; label: string; path: string[] }>): CountRow[] {
  const out: CountRow[] = [];
  for (const { key, label, path } of table) {
    const value = counterValue(at(stats, ...path));
    if (value !== null) out.push({ key, label, value });
  }
  return out;
}

/**
 * A WebP or AVIF copy refused for its size may still be rescued and kept:
 * what was dropped is the refusals less the rescues, when the optimizer
 * reports rescues; an optimizer that does not keeps the plain count.
 */
function declinedRows(stats: DaemonStatsResponse): CountRow[] {
  return rows(stats, DECLINED).map((row) => {
    const format = row.key === "size-webp" ? "webp" : row.key === "size-avif" ? "avif" : null;
    if (format === null) return row;
    const rescued = counterValue(at(stats, "image_budget_rescued", format));
    return rescued === null ? row : { ...row, value: Math.max(0, row.value - rescued) };
  });
}

export function workView(stats: DaemonStatsResponse | null | undefined): WorkView {
  if (!stats) return { byType: [], formats: [], declined: [], trouble: [] };
  const byType: WorkByType[] = [];
  for (const { key, label } of TYPES) {
    const written = counterValue(at(stats, "by_type", key, "count"));
    if (written === null) continue;
    byType.push({ key, label, written, timeUs: counterValue(at(stats, "by_type", key, "time_us")) });
  }
  const formats: CountRow[] = [];
  for (const { key, label } of FORMATS) {
    const value = counterValue(at(stats, "by_format", key));
    if (value !== null) formats.push({ key, label, value });
  }
  return { byType, formats, declined: declinedRows(stats), trouble: rows(stats, TROUBLE) };
}

/** Below this many jobs a 90th percentile says little: the table shows a dash. */
export const P90_MIN_JOBS = 100;

export interface ImageJobRow {
  key: "decoded" | "skipped";
  label: string;
  jobs: number;
  /** Milliseconds; null when not reported (the mean is sum / count). */
  mean: number | null;
  p50: number | null;
  /** Null when not reported or under P90_MIN_JOBS jobs. */
  p90: number | null;
  max: number | null;
}

const JOB_KINDS: ReadonlyArray<{ key: ImageJobRow["key"]; label: string }> = [
  { key: "decoded", label: "Jobs that reached the decode step (all the image's variants)" },
  { key: "skipped", label: "Jobs that ended before decoding (for example already done, unsupported type, or unreadable source)" },
];

/**
 * The time per image job, as the optimizer reports it: per kind the job
 * count, the mean (its sum over its count), the median, the 90th percentile
 * and the longest, in milliseconds. A job is one image notification or
 * warm-up, from the start of its handling to its end; waiting in the queue
 * is not part of it. A kind with no job, or not reported, has no row.
 */
export function imageJobRows(stats: DaemonStatsResponse | null | undefined): ImageJobRow[] {
  const out: ImageJobRow[] = [];
  for (const { key, label } of JOB_KINDS) {
    const summary = at(stats, "image_jobs", "duration_ms", key);
    const jobs = counterValue(at(summary, "count"));
    if (jobs === null || jobs === 0) continue;
    const sum = counterValue(at(summary, "sum"));
    const p90 = counterValue(at(summary, "p90"));
    out.push({
      key,
      label,
      jobs,
      mean: sum === null ? null : sum / jobs,
      p50: counterValue(at(summary, "p50")),
      p90: jobs < P90_MIN_JOBS ? null : p90,
      max: counterValue(at(summary, "max")),
    });
  }
  return out;
}

/** "Images written as WebP 40, AVIF 12, JPEG 5, PNG 2." or null when no format is reported. */
export function formatsLine(formats: readonly CountRow[]): string | null {
  if (formats.length === 0) return null;
  return `Images written as ${formats.map((f) => `${f.label} ${formatCount(f.value)}`).join(", ")}.`;
}

/** Refusals counted after the message was counted as received. */
const DISPATCH_REFUSALS = [
  "rejected_option_context",
  "rejected_empty_site",
  "rejected_hostname",
  "rejected_module_render",
  "rejected_sentinel",
] as const;

/**
 * "471 requests reported by the web server since the optimizer started: 51
 * handled, 415 already handled, 0 skipped, already being optimized, 5
 * refused." Every part is a total since the optimizer started. Handled is
 * what remains of the received count after the two skips and the refusals;
 * refused is named only when not zero. Null when the optimizer does not
 * report the received count.
 */
export function notificationsLine(stats: DaemonStatsResponse | null | undefined): string | null {
  const received = counterValue(at(stats, "notifications", "received"));
  if (received === null) return null;
  const dedup = counterValue(at(stats, "notifications", "skipped_dedup")) ?? 0;
  const inflight = counterValue(at(stats, "notifications", "skipped_inflight")) ?? 0;
  // Counted as received, then refused at or after dispatch: not handled.
  // (A wrong version or a damaged message is refused before the count.)
  const refused = DISPATCH_REFUSALS.reduce((sum, key) => sum + (counterValue(at(stats, "notifications", key)) ?? 0), 0);
  const handled = Math.max(0, received - dedup - inflight - refused);
  const noun = received === 1 ? "request" : "requests";
  return (
    `${formatCount(received)} ${noun} reported by the web server since the optimizer started: ${formatCount(handled)} handled, ` +
    `${formatCount(dedup)} already handled, ${formatCount(inflight)} skipped, already being optimized` +
    `${refused > 0 ? `, ${formatCount(refused)} refused` : ""}.`
  );
}

export const NOTIFICATIONS_HINT =
  "The module tells the optimizer about each request it could optimize. Already handled is not an error.";

/** The optimizer's health in words: its status and whether a worker thread is free. */
export function healthWord(status: unknown, ready: unknown): string | null {
  if (typeof status !== "string" || status === "") return null;
  if (status !== "ok") return "Failing";
  if (ready === false) return "Healthy, every worker thread busy";
  return "Healthy, ready";
}

/** The browser sandbox's state as a row value; null hides the row (browser analysis off). */
export function sandboxText(state: unknown): string | null {
  switch (state) {
    case "on":
      return "on";
    case "off":
      return "off: the browser runs without a sandbox";
    case "unavailable":
      return "not available, so browser analysis does not run";
    default:
      return null;
  }
}

/** Whether a system call filter is attached to the optimizer's process; null hides the row. */
export function syscallFilterText(state: unknown): string | null {
  switch (state) {
    case "filtered":
      return "on";
    case "none":
      return "off";
    case "unknown":
      return "unknown";
    default:
      return null;
  }
}

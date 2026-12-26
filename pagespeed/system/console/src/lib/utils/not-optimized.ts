// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.

/**
 * Why the module left content as it was: one entry per module counter whose
 * definition names a reason, read from the counter as the module defines it
 * (each one is incremented exactly where the module gives up on a resource).
 * NOT_OPTIMIZED has a fix; ALREADY_GOOD needs none (the result was no
 * smaller, or the format is one the module leaves alone). The Savings page lists both. The counts only grow and are mostly
 * context (a third-party host is a domain rejection on every page view), so
 * only DUE_TO_LOAD is also a finding. Nothing is said while the web server
 * warms up, and a counter the module does not report is left out, never 0.
 */

import type { Dialect } from "./dialect";
import { WARMUP_MS } from "./since";

export interface Reason {
  /** The row's anchor on Savings: `reason-<id>`. */
  id: string;
  counter: string;
  label: string;
  fix?: string;
  /** The setting the fix names and its built-in default, shown with its current value. */
  option?: [name: string, fallback: string];
  /** The fix as a configuration line, per web server. */
  snippets?: Partial<Record<Dialect, string>>;
  /** Text that finds these resources in the module log (a Logs `q=` filter), and the level it is logged at. */
  logs?: { text: string; level: "warning" | "info" };
  /** Nothing the count itself asks to be done: said as a note, not as a reason to act on. */
  note?: true;
}

/** Images whose format the module recognizes and never optimizes: SVG and ICO. */
export const UNSUPPORTED_FORMAT = "image_rewrites_dropped_unsupported_format";
/** Images whose format was not recognized; without UNSUPPORTED_FORMAT, SVG and ICO files are among them. */
const UNKNOWN_FORMAT = "image_rewrites_dropped_mime_type_unknown";

/** The Logs address that lists a reason's resources; null when the log does not name them. */
export function reasonLogsHref(reason: Reason): string | null {
  return reason.logs === undefined ? null : `#/logs?source=module&level=${reason.logs.level}&q=${encodeURIComponent(reason.logs.text)}`;
}

/** One configuration line in the three web servers' forms. */
function setting(name: string, value: string): Partial<Record<Dialect, string>> {
  return { apache: `ModPagespeed${name} ${value}`, nginx: `pagespeed ${name} ${value};`, iis: `pagespeed ${name} ${value}` };
}

/** The one reason that is also a finding (alerts.ts): it is worth acting on while it rises. */
export const DUE_TO_LOAD = "image_rewrites_dropped_due_to_load";

/** Images skipped under load are worth a change from this many on ... */
export const LOAD_MIN_COUNT = 10;
/** ... and this share of the skipped plus rewritten images (an image skipped and later rewritten is in both). */
export const LOAD_MIN_SHARE = 0.05;

export interface LoadSkips {
  count: number;
  /** Images rewritten (image_rewrites); null when not reported. */
  rewritten: number | null;
  /** True when the skips are many enough, and a large enough share, to recommend a change. */
  worthChanging: boolean;
  /** "1 skipped under load, 17 rewritten"; "1 image skipped under load" without a rewritten count. */
  baseText: string;
}

/** The images skipped under load, with their base and whether that is worth a change. */
export function loadSkips(vars: Record<string, unknown> | null): LoadSkips | null {
  const count = reasonCount(vars, DUE_TO_LOAD);
  if (count === undefined || count <= 0) return null;
  const rewritten = reasonCount(vars, "image_rewrites") ?? null;
  const attempted = rewritten === null ? null : rewritten + count;
  const share = attempted === null ? null : count / attempted;
  const worthChanging = count >= LOAD_MIN_COUNT && (share === null || share >= LOAD_MIN_SHARE);
  // No "of N images": the module counts rewrites written and skips attempted,
  // so their sum is not a count of images.
  const baseText =
    rewritten === null
      ? `${fmt(count)} ${count === 1 ? "image" : "images"} skipped under load`
      : `${fmt(count)} skipped under load, ${fmt(rewritten)} rewritten`;
  return { count, rewritten, worthChanging, baseText };
}

/** The Savings row's text for images skipped under load: the fix only when it is worth making. */
export function loadFixText(skips: LoadSkips): string {
  return skips.worthChanging
    ? `${skips.baseText}. Raise ImageMaxRewritesAtOnce if the server has spare CPU, or add capacity.`
    : `${skips.baseText}; no change needed.`;
}

const UNKNOWN_FORMAT_LOG = { text: "could not be discovered from reading magic bytes", level: "info" } as const;

export const NOT_OPTIMIZED: readonly Reason[] = [
  {
    id: "domain",
    counter: "resource_url_domain_rejections",
    label: "Domain not authorized",
    fix: "Authorize the domains you serve resources from, such as a CDN, with the Domain setting; third-party hosts can stay as they are.",
    snippets: setting("Domain", "https://cdn.example.com"),
  },
  {
    id: "not-safe",
    counter: "num_cache_control_not_rewritable_resources",
    label: "Not safe to optimize",
    fix: "Send these resources with caching headers that allow storing them, without no-transform. Failed fetches are counted here too.",
  },
  {
    id: "css-parse",
    counter: "css_filter_parse_failures",
    label: "CSS that could not be parsed",
    fix: "Logs lists the files.",
    logs: { text: "CSS parsing error", level: "warning" },
  },
  {
    id: "js-minify",
    counter: "javascript_minification_failures",
    label: "Scripts not minified",
    fix: "The minifier could not process these; Logs names them. They are served as they are.",
    logs: { text: "Javascript minification failed", level: "info" },
  },
  {
    id: "load",
    counter: DUE_TO_LOAD,
    label: "Images skipped under load",
    fix: "Raise ImageMaxRewritesAtOnce if the server has spare CPU, or add capacity.",
    option: ["ImageMaxRewritesAtOnce", "8"],
    snippets: setting("ImageMaxRewritesAtOnce", "16"),
  },
  {
    id: "resolution",
    counter: "image_norewrites_high_resolution",
    label: "Images over the resolution limit",
    fix: "These images are larger than ImageResolutionLimitBytes allows (four bytes per pixel) and are served as they are. Raise the limit if the server has the memory to decode them. An image whose size cannot be read counts here too.",
    option: ["ImageResolutionLimitBytes", "33554432"],
    snippets: setting("ImageResolutionLimitBytes", "67108864"),
  },
  {
    id: "image-format",
    counter: UNKNOWN_FORMAT,
    label: "Unrecognized image format",
    fix: "Check that those URLs serve real, intact images.",
    logs: UNKNOWN_FORMAT_LOG,
  },
];

/** The same count from a module that counts SVG and ICO files with it. */
const UNKNOWN_FORMAT_WITH_SVG: Reason = {
  id: "image-format",
  counter: UNKNOWN_FORMAT,
  label: "Unrecognized image format",
  fix: "SVG and ICO files count here and need nothing.",
  logs: UNKNOWN_FORMAT_LOG,
  note: true,
};

export const ALREADY_GOOD: readonly Reason[] = [
  { id: "no-smaller", counter: "image_rewrites_dropped_nosaving_noresize", label: "Recompressed image was not smaller" },
  { id: "resized-no-smaller", counter: "image_rewrites_dropped_nosaving_resize", label: "Resized image no smaller" },
  { id: "svg-ico", counter: UNSUPPORTED_FORMAT, label: "SVG or ICO file, never changed" },
];

/**
 * The reasons the Overview may name as the one thing holding savings back:
 * each has an operator fix that is safe to recommend, and all count
 * resources, so the largest is a fair pick. The HTML cache's refusals
 * (cookies, authentication, private or no-store) are never candidates: they
 * are the safe default working as designed, and they are counted per
 * request, so they would always win on a site with traffic.
 */
export const HOLDING_BACK_CANDIDATES: readonly { counter: string; line: (n: number) => string }[] = [
  {
    counter: "resource_url_domain_rejections",
    line: (n) => (n === 1 ? "1 resource skipped: its host is not authorized." : `${fmt(n)} resources skipped: their host is not authorized.`),
  },
  {
    counter: "num_cache_control_not_rewritable_resources",
    line: (n) =>
      n === 1
        ? "1 skip of a resource not safe to optimize (for example caching headers that do not allow storing, or a failed fetch)."
        : `${fmt(n)} skips of resources not safe to optimize (for example caching headers that do not allow storing, or a failed fetch). Counted per attempt, so one resource can count more than once.`,
  },
  {
    counter: "css_filter_parse_failures",
    line: (n) => (n === 1 ? "1 stylesheet skipped: its CSS could not be parsed." : `${fmt(n)} stylesheets skipped: their CSS could not be parsed.`),
  },
  { counter: DUE_TO_LOAD, line: (n) => (n === 1 ? "1 image skipped under load." : `${fmt(n)} images skipped under load.`) },
];

/** The words for the Overview's and Cache's holding-back line: a suggestion, not a fault. */
export const TUNING = { label: "Optional tuning, since the web server started or reloaded:", link: "Tune" } as const;

function fmt(n: number): string {
  return n.toLocaleString("en-US");
}

/** The one reason the Overview names, with its line; null while warming up or when none counts. */
export function holdingBack(
  vars: Record<string, unknown> | null,
  atMs: number | undefined,
): { reason: Reason; count: number; text: string } | null {
  if (!pastWarmup(vars, atMs)) return null;
  let best: { reason: Reason; count: number; text: string } | null = null;
  for (const candidate of HOLDING_BACK_CANDIDATES) {
    const count = reasonCount(vars, candidate.counter) ?? 0;
    const reason = NOT_OPTIMIZED.find((r) => r.counter === candidate.counter);
    if (reason === undefined || count <= 0 || (best !== null && count <= best.count)) continue;
    // A few images skipped under load are no reason to change a setting.
    const load = candidate.counter === DUE_TO_LOAD ? loadSkips(vars) : null;
    if (candidate.counter === DUE_TO_LOAD && !load?.worthChanging) continue;
    best = {
      reason,
      count,
      text: load ? `${load.baseText}.` : candidate.line(count),
    };
  }
  return best;
}

/**
 * The reason to name where little was saved: the Overview's (holdingBack),
 * else the largest other one the operator can act on. Null when there is
 * none: a reason that is a note, images skipped under load too rarely to
 * change a setting, and what is already good (ALREADY_GOOD) are none. One
 * file is enough, as in the list on Savings: "little left to save" never
 * stands beside a row with something to do.
 */
export function heldBackBy(vars: Record<string, unknown> | null, atMs: number | undefined): { reason: Reason; count: number } | null {
  const lead = holdingBack(vars, atMs);
  if (lead !== null) return { reason: lead.reason, count: lead.count };
  const rows = (reasonRows(vars, atMs, NOT_OPTIMIZED) ?? []).filter((r) => r.reason.note !== true && r.reason.counter !== DUE_TO_LOAD);
  return rows.reduce<{ reason: Reason; count: number } | null>((best, r) => (best === null || r.count > best.count ? r : best), null);
}

/** The Savings address of a reason's row. */
export function reasonHref(reason: Reason): string {
  return `#/savings?section=holding-back&reason=${reason.id}`;
}

/** A counter's value; undefined when absent or not a number. */
export function reasonCount(vars: Record<string, unknown> | null, counter: string): number | undefined {
  const v = vars?.[counter];
  return typeof v === "number" && Number.isFinite(v) ? v : undefined;
}

/**
 * True when the module counters are past warm-up at `atMs`: a module start
 * that is unknown, or less than WARMUP_MS before, says nothing yet.
 */
export function pastWarmup(vars: Record<string, unknown> | null, atMs: number | undefined): boolean {
  const start = reasonCount(vars, "process_start_ms");
  return start !== undefined && start > 0 && atMs !== undefined && atMs - start >= WARMUP_MS;
}

/** The reasons with a count above 0, in table order; null while warming up. */
export function reasonRows(
  vars: Record<string, unknown> | null,
  atMs: number | undefined,
  reasons: readonly Reason[],
): { reason: Reason; count: number }[] | null {
  if (!pastWarmup(vars, atMs)) return null;
  return reasons.flatMap((reason) => {
    const count = reasonCount(vars, reason.counter) ?? 0;
    if (count <= 0) return [];
    const withSvg = reason.counter === UNKNOWN_FORMAT && reasonCount(vars, UNSUPPORTED_FORMAT) === undefined;
    return [{ reason: withSvg ? UNKNOWN_FORMAT_WITH_SVG : reason, count }];
  });
}

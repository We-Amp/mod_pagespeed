// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.

/**
 * Unconditional Markdown requests: GETs that prefer Markdown and send no
 * validator (If-None-Match, If-Modified-Since). Each is counted in one of
 * the daemon_markdown_unconditional_* buckets, so the buckets add up to all
 * of them. Repeats from an agent that sends no validator are counted each
 * time: this is not a count of first fetches.
 */

const PREFIX = "daemon_markdown_unconditional_";

export const MARKDOWN_UNCONDITIONAL_TEXT = {
  heading: "Unconditional Markdown requests",
  hit: "Markdown copy sent",
  missNoCopy: "page stored, no Markdown copy yet",
  missNoPage: "no servable stored page",
  missStalePage: "stored page stale",
  excluded: "excluded by the request or configuration",
  unmapped: "unmapped reason (must stay at zero)",
  hitRate: "Markdown answered",
  missNoCopyRate: "no copy yet, per 1000",
  note: "GET requests that prefer Markdown and send no validator; each lands in one bucket. Answered is the share sent the Markdown copy, among the requests that were not excluded.",
} as const;

export interface MarkdownUnconditionalView {
  total: number;
  hit: number;
  missNoCopy: number;
  missNoPage: number;
  missStalePage: number;
  excluded: number;
  unmapped: number;
  /** hit / (hit + the three misses), as a whole percent; null with none. */
  hitPercent: number | null;
  /** miss_no_copy per 1000 unconditional requests; null with none. */
  missNoCopyPerThousand: number | null;
}

function count(stats: Record<string, unknown>, name: string): number {
  const value = stats[PREFIX + name];
  return typeof value === "number" && Number.isFinite(value) && value > 0 ? value : 0;
}

/** The view, or null when the server counts none (an older module). */
export function markdownUnconditionalView(stats: Record<string, unknown>): MarkdownUnconditionalView | null {
  if (!(PREFIX + "hit" in stats)) return null;
  const hit = count(stats, "hit");
  const missNoCopy = count(stats, "miss_no_copy");
  const missNoPage = count(stats, "miss_no_page");
  const missStalePage = count(stats, "miss_stale_page");
  const excluded = count(stats, "excluded");
  const unmapped = count(stats, "unmapped");
  const total = hit + missNoCopy + missNoPage + missStalePage + excluded + unmapped;
  const eligible = hit + missNoCopy + missNoPage + missStalePage;
  return {
    total,
    hit,
    missNoCopy,
    missNoPage,
    missStalePage,
    excluded,
    unmapped,
    hitPercent: eligible > 0 ? Math.round((hit / eligible) * 100) : null,
    missNoCopyPerThousand: total > 0 ? Math.round((missNoCopy / total) * 1000) : null,
  };
}

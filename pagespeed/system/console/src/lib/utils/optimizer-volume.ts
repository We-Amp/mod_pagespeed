// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.

/**
 * Whether the web server's processes can use the optimizer's cache, from the
 * five optimizer_volume_* gauges of the module's statistics
 * (pagespeed/system/optimizer_volume_state.h, which has the rules applied
 * here). The gauges cover the whole server on every console, and all its
 * optimizer directories: one process that fails is a failure.
 */

import { formatLocalDateTime } from "$lib/utils/format";

/** A failure this much older than the last sign of a process with the cache open is over. */
export const VOLUME_STALE_MS = 3 * 60_000;
/** A failure that ends sooner is an ordinary start or purge. */
export const VOLUME_GRACE_MS = 2 * 60_000;

/** OptimizerVolumeProblem's numbers. */
export const VOLUME_PROBLEM = {
  notAnswering: 1,
  missing: 2,
  busy: 3,
  damaged: 4,
  noPermission: 5,
  cannotOpen: 6,
  notPublished: 7,
  mismatch: 8,
  replacedTooOften: 9,
  moved: 10,
  libraryUnusable: 11,
  halfConfigured: 12,
  changedWhileOpening: 13,
  openToOthers: 14,
} as const;

export interface VolumeTrouble {
  reason: number;
  /** Epoch ms since when, or 0 when not known. */
  since: number;
  /** A process has stopped trying: it needs a restart of the web server. */
  gaveUp: boolean;
}

/**
 * The failure to report, or null: none, one that is over, one still within
 * its grace, a module without the gauges, or no optimizer configured (the
 * gauges then stay 0).
 */
export function volumeTrouble(vars: Record<string, number> | null | undefined): VolumeTrouble | null {
  const v = (name: string): number => {
    const n: unknown = vars?.[`optimizer_volume_${name}`];
    return typeof n === "number" && Number.isFinite(n) && n > 0 ? n : 0;
  };
  const failed = v("failed_ms");
  if (failed === 0 || failed + VOLUME_STALE_MS <= v("attached_ms")) return null;
  const since = v("failing_since_ms");
  const gaveUpAt = v("gave_up_ms");
  const gaveUp = gaveUpAt > 0 && gaveUpAt + VOLUME_STALE_MS > failed;
  if (!gaveUp && (since === 0 || failed - since < VOLUME_GRACE_MS)) return null;
  return { reason: v("reason"), since, gaveUp };
}

const SAME_RELEASE = "Install module and optimizer packages from the same release, then restart the web server and the optimizer.";
const RESTART_OPTIMIZER =
  "Restart the optimizer; the web server then opens its cache by itself. If this stays, install module and optimizer " +
  "packages from the same release.";
const PERMISSION =
  "Give the web server's user access to the optimizer's cache directory: membership of the pagespeed group, or on IIS " +
  "Modify for the application pool's identity. Then restart the web server.";

/** Per reason: why, and the fix (undefined: the finding's own fix, the path). */
const TEXT: Record<number, { why: string; fix?: string }> = {
  [VOLUME_PROBLEM.notAnswering]: {
    why: "the optimizer does not answer on the socket the module uses",
    fix: "Check that the optimizer runs and that the web server's DaemonSocketPath names its socket.",
  },
  [VOLUME_PROBLEM.missing]: {
    why: "there is no cache of the size the optimizer uses now",
    fix: RESTART_OPTIMIZER,
  },
  [VOLUME_PROBLEM.busy]: {
    why: "another process keeps the cache busy",
    fix: "Restart the optimizer if this does not end by itself.",
  },
  [VOLUME_PROBLEM.damaged]: {
    why: "the cache is damaged",
    fix: "Restart the optimizer: it repairs its cache when it starts.",
  },
  [VOLUME_PROBLEM.noPermission]: { why: "the web server has no permission to read it", fix: PERMISSION },
  [VOLUME_PROBLEM.cannotOpen]: {
    why: "the cache cannot be opened; the module log gives the reason",
    fix:
      "Correct the cause the module log names. If it names none, install module and optimizer packages from the same " +
      "release, then restart the web server and the optimizer.",
  },
  [VOLUME_PROBLEM.openToOthers]: {
    why: "other users of the server have access to the cache file, so it is not used",
    fix: "Restart the optimizer: it sets the file's permissions when it starts.",
  },
  [VOLUME_PROBLEM.notPublished]: {
    why: "the optimizer does not say which cache it uses, or the web server cannot read it",
    fix: RESTART_OPTIMIZER,
  },
  [VOLUME_PROBLEM.mismatch]: { why: "the module and the optimizer do not belong together", fix: SAME_RELEASE },
  [VOLUME_PROBLEM.replacedTooOften]: {
    why: "the optimizer replaced its cache more often than one process can follow",
    fix: "Restart the web server.",
  },
  [VOLUME_PROBLEM.moved]: {
    why: "the optimizer moved to a new cache directory, and DaemonVolumePath still names the old one",
  },
  [VOLUME_PROBLEM.libraryUnusable]: {
    why: "the optimizer's library is missing or older than this module needs",
    fix: SAME_RELEASE,
  },
  [VOLUME_PROBLEM.halfConfigured]: {
    why: "only one of DaemonSocketPath and DaemonVolumePath is set",
    fix: "Set both DaemonSocketPath and DaemonVolumePath, or neither, then restart the web server.",
  },
  [VOLUME_PROBLEM.changedWhileOpening]: {
    why: "the optimizer keeps replacing its cache",
    fix: RESTART_OPTIMIZER,
  },
};
const UNKNOWN = { why: "the module log gives the reason", fix: RESTART_OPTIMIZER };

/** The finding's sentence: who, since when, why, and what a visitor notices. */
export function volumeTroubleText(t: VolumeTrouble): string {
  const since = t.since > 0 ? ` since ${formatLocalDateTime(t.since)}` : "";
  return (
    `At least one web server process has not been able to use the optimizer's cache${since}: ` +
    `${(TEXT[t.reason] ?? UNKNOWN).why}. Pages are served normally, but the CSS, JavaScript and images that ` +
    "such a process serves are not optimized."
  );
}

/** What to do; undefined for the finding's own fix (the path). */
export function volumeTroubleFix(t: VolumeTrouble): string | undefined {
  const fix = (TEXT[t.reason] ?? UNKNOWN).fix;
  if (fix === undefined || !t.gaveUp || /restart the web server/i.test(fix)) return fix;
  return `${fix} Then restart the web server: a process has stopped trying.`;
}

// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.

/**
 * Every string the savings split shows, in one place. The split divides the
 * bytes saved by the optimizer's cache into what compression saved and what
 * optimization saved; the notes are whole sentences that name both parts.
 */
export const SPLIT_TEXT = {
  /** Shown when the optimizer does not report the split at all (an older version). */
  notReported: "This optimizer version does not split its savings into compression and optimization.",
  encodingLabel: "Saved by compression",
  rewriteLabel: "Saved by optimization",
} as const;

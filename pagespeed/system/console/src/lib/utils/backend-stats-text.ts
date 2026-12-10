// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.

import { formatCount } from "./format";

/** Rows whose number is not a count (an identifier, a version, a port, a size): written as the server wrote it. */
const NOT_A_COUNT = /\b(id|pid|version|port|bytes|size|path)\b/i;

/**
 * A count in the backend statistics as the rest of the console writes
 * counts: "18938" reads "18,938", "871951 (92.80%)" reads "871,951 (92.80%)".
 * A row that is not a count (NOT_A_COUNT), and text that does not start
 * with a whole number, are left as the server wrote them.
 */
export function backendStatValue(key: string, value: string): string {
  if (NOT_A_COUNT.test(key)) return value;
  const m = value.match(/^(\d+)(\s.*)?$/);
  return m === null ? value : `${formatCount(Number(m[1]))}${m[2] ?? ""}`;
}

/** A row that is a sentence about the section (its "Scope"), not a figure. */
export function isBackendStatNote(key: string): boolean {
  return key === "Scope";
}

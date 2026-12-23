// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.

/**
 * What a public console (PublicAdminAccess on) keeps from a reader who does
 * not come from the server itself: the query values of URLs, the optimizer's
 * entries whose URL has a query, and its log.
 */
import { errorCode } from "$lib/utils/daemon";

/** How to see it after all; docs/operations-monitoring.md has the same words. */
const HOW_TO_SEE =
  "open the console from the server itself, for example through an SSH tunnel, or turn PublicAdminAccess off.";

export const HIDDEN_QUERY_NOTE = `Query values are hidden because this console is public (PublicAdminAccess on). To see them, ${HOW_TO_SEE}`;
export const HIDDEN_ENTRY_NOTE = `The optimizer's record of a URL with a query is hidden because this console is public (PublicAdminAccess on). To see it, ${HOW_TO_SEE}`;
export const HIDDEN_LOG_NOTE = `The optimizer log is hidden because this console is public (PublicAdminAccess on). To see it, ${HOW_TO_SEE}`;

/** The module's answer for what the optimizer keeps from such a reader. */
export function isHiddenFromPublic(error: Error | null): boolean {
  return errorCode(error) === "hidden_from_public_reader";
}

/** Whether an answer has its query values hidden. */
export function queryValuesHidden(answer: unknown): boolean {
  return answer !== null && typeof answer === "object" && (answer as { query_values_hidden?: unknown }).query_values_hidden === true;
}

/** Whether a URL of such an answer has a hidden query: it names no entry that can be opened. */
export function hasHiddenQuery(url: unknown): boolean {
  return typeof url === "string" && /[?&;](?:[^=&;]*=)?\*\*\*(?=[&;]|$)/.test(url);
}

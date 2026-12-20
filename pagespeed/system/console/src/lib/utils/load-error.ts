// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.

/**
 * What a failed first load says: a title in words, one line on the likely
 * cause, and the transport message kept apart for whoever needs it. The
 * transport message ("HTTP 404: ...") is never the page's text.
 */

/** Why the read failed, as far as the answer tells. */
export type LoadErrorKind =
  | "no-answer"
  | "not-found"
  | "unauthorized"
  | "refused"
  | "rejected"
  | "server"
  | "unreadable"
  | "other";

export interface LoadErrorText {
  kind: LoadErrorKind;
  /** "Could not load <noun>." */
  title: string;
  /** One or two plain sentences on the likely cause. */
  cause: string;
  /** The message as the client reported it; null when there is none. */
  raw: string | null;
}

import { formatClock, formatSpan } from "./format";

const STATUS_PREFIX = /^HTTP (\d{3})\b/;

/** The message of an error or a string; null for anything without one. */
function rawMessage(error: unknown): string | null {
  if (typeof error === "string") return error === "" ? null : error;
  if (error instanceof Error) return error.message === "" ? null : error.message;
  return null;
}

/**
 * The HTTP status behind `error`: the `status` of an API error, or the one a
 * message of the form "HTTP 404: ..." names. Null when no answer carried one.
 */
export function loadErrorStatus(error: unknown): number | null {
  if (error !== null && typeof error === "object") {
    const status = (error as { status?: unknown }).status;
    if (typeof status === "number" && Number.isInteger(status)) return status;
  }
  const match = STATUS_PREFIX.exec(rawMessage(error) ?? "");
  return match ? Number(match[1]) : null;
}

function isNoAnswer(error: unknown): boolean {
  if (error instanceof Error && error.name === "NetworkError") return true;
  return rawMessage(error) === "cannot reach the server";
}

export function loadErrorKind(error: unknown): LoadErrorKind {
  if (isNoAnswer(error)) return "no-answer";
  const status = loadErrorStatus(error);
  if (status === null) return "other";
  if (status === 404) return "not-found";
  if (status === 401) return "unauthorized";
  if (status === 403) return "refused";
  if (status >= 500 && status <= 599) return "server";
  if (status >= 400 && status <= 499) return "rejected";
  // An answer that arrived but could not be read as the expected data.
  if (status >= 200 && status <= 299) return "unreadable";
  return "other";
}

const CAUSES: Record<LoadErrorKind, string> = {
  "no-answer": "The web server did not answer. It may be stopped or restarting, or the connection to it is down.",
  "not-found":
    "The web server does not know this view. The module on this web server may be older than this console, or the view is not served at this address.",
  unauthorized: "The web server refused this request. This view may need a sign-in, or be restricted for this address.",
  refused: "The web server, or a proxy in front of it, refuses this view. Access rules in the server configuration decide who may open it.",
  rejected: "The web server did not accept this request.",
  server: "The web server, or a proxy in front of it, reported an error while answering. The web server's error log may say why.",
  unreadable:
    "The web server answered, but not with the data this view expects. Something between this console and the web server may have changed the answer.",
  other: "The load failed for a reason this console does not recognize. See Technical details.",
};

/**
 * The text for a failed load of `noun` ("the statistics", "the rule packs"):
 * the noun completes "Could not load ...".
 */
export function describeLoadError(error: unknown, noun: string): LoadErrorText {
  const kind = loadErrorKind(error);
  return { kind, title: `Could not load ${noun}.`, cause: CAUSES[kind], raw: rawMessage(error) };
}

export interface RefreshNoticeText {
  /** "Could not refresh. Showing figures from 14:02:10." Fixed while the failure lasts. */
  line: string;
  /** "Trying again in 20 s.", or null when no attempt is scheduled. Changes every second. */
  retry: string | null;
  /** The likely cause in words (describeLoadError). */
  cause: string;
  /** The transport message, for "Technical details" only. */
  raw: string | null;
}

/**
 * The words of a failed refresh above figures already on screen: how old the
 * figures are (`updatedAt`, epoch ms of the last answer, when the page knows
 * it) and when the next attempt is (`nextAt`, the poller's schedule; none
 * while auto-refresh is paused). Never claims data the page does not have.
 * The countdown is apart from `line` so a page can announce the fixed words
 * once and show the countdown outside its live region.
 */
export function refreshNoticeText(
  error: unknown,
  updatedAt: number | null,
  nextAt: number | null,
  now: number,
): RefreshNoticeText {
  const parts = ["Could not refresh."];
  if (updatedAt !== null && Number.isFinite(updatedAt) && updatedAt > 0) {
    parts.push(`Showing figures from ${formatClock(updatedAt)}.`);
  }
  const retry =
    nextAt !== null && Number.isFinite(nextAt) && nextAt > now
      ? `Trying again in ${formatSpan(Math.ceil((nextAt - now) / 1000))}.`
      : null;
  const text = describeLoadError(error, "");
  return { line: parts.join(" "), retry, cause: text.cause, raw: text.raw };
}

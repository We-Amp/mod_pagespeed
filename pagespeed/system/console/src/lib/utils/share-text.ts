// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.

// Text the console hands out (a copied finding, a copied answer, the log
// entries shown): plain text, with the diagnostics bundle's redaction --
// client addresses and DaemonHtmlCachePolicy text in each line, then path
// parameters, secrets and query strings in the whole. No masking of its own.

import type { ActiveAlert } from "$lib/alerts";
import { cutPolicyText, maskClientAddresses, scrubSecrets, stripQueryStrings, stripUrlParameters } from "./diagnostics";

/** `text` as the diagnostics bundle would share it (its default: query strings removed). */
export function redactForSharing(text: string): string {
  const lines = text.split("\n").map((line) => maskClientAddresses(cutPolicyText(line)));
  return stripQueryStrings(scrubSecrets(stripUrlParameters(lines.join("\n"))));
}

const iso = (ms: number): string => new Date(ms).toISOString();

/** One finding: title, message, fix, the log lines it quotes, the console version and the time. */
export function findingCopyText(finding: ActiveAlert, consoleVersion: string, atMs: number): string {
  const lines = [finding.label, finding.message, `Fix: ${finding.fix}`];
  if (finding.details.length > 0) lines.push("Evidence:", ...finding.details.map((line) => `  ${line}`));
  lines.push(`Console: ${consoleVersion}`, `Time: ${iso(atMs)}`);
  return redactForSharing(`${lines.join("\n")}\n`);
}

/** A URL's answer as its page gives it: the verdict, the sizes and the reasons shown. */
export interface UrlAnswer {
  url: string;
  verdict: string;
  /** "What the cache holds" rows, "label: state text". */
  holds: string[];
  /** What a client gets; null when the page does not say. */
  sizes: string | null;
  /** The reasons or counters the page shows, one line each. */
  reasons: string[];
}

export function urlAnswerText(answer: UrlAnswer, consoleVersion: string, atMs: number): string {
  const lines = [`URL: ${answer.url}`, answer.verdict];
  if (answer.sizes !== null) lines.push(answer.sizes);
  if (answer.holds.length > 0) lines.push("What the cache holds:", ...answer.holds.map((line) => `  ${line}`));
  if (answer.reasons.length > 0) lines.push("Reasons:", ...answer.reasons.map((line) => `  ${line}`));
  lines.push(`Console: ${consoleVersion}`, `Time: ${iso(atMs)}`);
  return redactForSharing(`${lines.join("\n")}\n`);
}

/** A log entry as the download writes it. */
export interface SharedLogEntry {
  ts: number | null;
  source: string;
  level: string;
  text: string;
}

/** The entries shown, oldest first as given, one line each: time, source, level, text. */
export function logEntriesText(entries: readonly SharedLogEntry[], consoleVersion: string, atMs: number): string {
  const lines = [`Log entries shown in the console (${entries.length})`, `Console: ${consoleVersion}`, `Time: ${iso(atMs)}`, ""];
  for (const e of entries) lines.push(`${e.ts === null ? "-" : iso(e.ts)} ${e.source} ${e.level} ${e.text.replace(/\n/g, " ")}`);
  return redactForSharing(`${lines.join("\n")}\n`);
}

/** The download's file name: what it holds and when, safe on every file system. */
export function logEntriesFileName(atMs: number): string {
  return `log-entries-${iso(atMs).replace(/\.\d+Z$/, "Z").replace(/:/g, "-")}.txt`;
}

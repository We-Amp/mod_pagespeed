// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.

/**
 * Which web server's configuration syntax a snippet is shown in. The console
 * offers one tab per syntax and preselects: the tab chosen in this page view,
 * else the server the module reports in its `/config` answer (`server_type`),
 * else the tab remembered from an earlier visit; each only when the snippet
 * at hand has that server. Otherwise no tab is preselected and the snippet
 * asks the operator to pick one. The `Server` response header is never used:
 * a proxy in front of the web server writes its own. Storage that refuses
 * (private mode, blocked site data) costs only the memory across visits.
 */

export type Dialect = "apache" | "nginx" | "iis";

/** Tab order and labels. */
export const DIALECTS: readonly { id: Dialect; label: string }[] = [
  { id: "apache", label: "Apache" },
  { id: "nginx", label: "nginx" },
  { id: "iis", label: "IIS" },
];

export const DIALECT_STORAGE_KEY = "pagespeed.snippet.dialect";

const isDialect = (v: unknown): v is Dialect => DIALECTS.some((d) => d.id === v);

/** A web server the module can report it runs in; Envoy has no snippet syntax of its own here. */
export type ServerType = Dialect | "envoy";

/** Display names of the servers the module can report. */
export const SERVER_LABELS: Readonly<Record<ServerType, string>> = {
  apache: "Apache",
  nginx: "nginx",
  iis: "IIS",
  envoy: "Envoy",
};

/** The server a `/config` answer's `server_type` names, or null when it is absent, empty or unknown. */
export function serverTypeOf(value: unknown): ServerType | null {
  return typeof value === "string" && Object.hasOwn(SERVER_LABELS, value) ? (value as ServerType) : null;
}

let reported: ServerType | null = null;
let chosen: Dialect | null = null;
const listeners = new Set<() => void>();

function defaultStorage(): Storage | null {
  try {
    return globalThis.localStorage ?? null;
  } catch {
    return null;
  }
}

/** Called with the `/config` answer's `server_type`; every snippet on the page follows a change. */
export function noteServerType(value: unknown): void {
  const t = serverTypeOf(value);
  if (t === null || t === reported) return;
  reported = t;
  for (const fn of listeners) fn();
}

/** The server the module reported it runs in, if it did. */
export function reportedServerType(): ServerType | null {
  return reported;
}

/**
 * The syntax-neutral form of a snippet made of PageSpeed options only
 * ("ImageMaxRewritesAtOnce 16"), read from its nginx form; null when any of
 * its lines is not a plain option (a block, a server's own directive).
 */
export function neutralSnippet(snippets: Partial<Record<Dialect, string>>): string | null {
  const nginx = snippets.nginx;
  if (nginx === undefined) return null;
  const lines = nginx.split("\n").map((line) => /^pagespeed\s+(.+?);\s*$/.exec(line.trim())?.[1]);
  return lines.length > 0 && lines.every((l) => l !== undefined) ? lines.join("\n") : null;
}

/**
 * The tab to preselect among the servers one snippet offers: the chosen,
 * the reported, then the remembered one, whichever it offers first; else
 * none (undefined), and the snippet asks for a pick.
 */
export function pickDialect<T extends Dialect>(
  offered: readonly T[],
  storage: Storage | null = defaultStorage(),
): T | undefined {
  let remembered: string | null | undefined = null;
  try {
    remembered = storage?.getItem(DIALECT_STORAGE_KEY);
  } catch {
    // Ignore: nothing remembered.
  }
  for (const candidate of [chosen, reported, isDialect(remembered) ? remembered : null]) {
    const hit = offered.find((d) => d === candidate);
    if (hit !== undefined) return hit;
  }
  return undefined;
}

/** The operator picked a tab: it holds for this page view and is remembered. */
export function chooseDialect(dialect: Dialect, storage: Storage | null = defaultStorage()): void {
  chosen = dialect;
  try {
    storage?.setItem(DIALECT_STORAGE_KEY, dialect);
  } catch {
    // Ignore: the choice holds for this page view.
  }
  for (const fn of listeners) fn();
}

/** Calls `fn` on every choice, so every snippet on the page follows it; returns the unsubscribe. */
export function onDialectChoice(fn: () => void): () => void {
  listeners.add(fn);
  return () => {
    listeners.delete(fn);
  };
}

/** Forget the page view's state (tests). */
export function resetDialectForTesting(): void {
  reported = null;
  chosen = null;
}

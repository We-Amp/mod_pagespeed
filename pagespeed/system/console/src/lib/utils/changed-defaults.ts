// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.

/** The Configuration page's "Changed defaults": the settings an operator changed, from the module's own list. */

export interface ChangedDefault {
  name: string;
  value: string;
  default: string;
  /** What the change means, for the settings whose name does not say it. */
  note: string | null;
}

/** The settings the module's list covers. */
const COVERED =
  "`BlockPurges`, `IgnoreClientDirectives`, `PublicAdminAccess`, `DaemonHtmlCachePolicy`, `DaemonHtmlCacheIgnoreCookie`, " +
  "`DaemonHtmlCacheCredentialed`, `ImplicitCacheTtlMs`, `DisableRewriteOnNoTransform` and `HonorCsp`";

export const CHANGED_DEFAULTS_TEXT = {
  title: "Changed defaults",
  columns: ["Setting", "Value", "Default"],
  none: `These settings are all at their default: ${COVERED}.`,
  covers: `This list covers only ${COVERED}.`,
} as const;

function noteOf(name: string, value: string): string | null {
  if (name === "HonorCsp" && /^(off|false)$/i.test(value)) {
    return "Optimizations that a page's Content-Security-Policy refuses are applied anyway.";
  }
  if (name === "IgnoreClientDirectives") return "Which requests of a visitor, to reload or not to transform, have no effect.";
  if (name === "BlockPurges") return "Which purges over the network are refused.";
  return null;
}

/** The rows of the answer's `changed_defaults`; null when the module does not send it. */
export function changedDefaults(raw: unknown): ChangedDefault[] | null {
  if (!Array.isArray(raw)) return null;
  return raw.flatMap((r: unknown) => {
    const row = (r ?? {}) as Record<string, unknown>;
    if (typeof row.name !== "string" || row.name === "") return [];
    const value = String(row.value ?? "");
    const shown = (v: string) => (v === "" ? "not set" : v);
    return [{ name: row.name, value: shown(value), default: shown(String(row.default ?? "")), note: noteOf(row.name, value) }];
  });
}

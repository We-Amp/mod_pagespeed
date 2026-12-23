// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.

/**
 * The Rule packs page's model: the module's JSON status (schema 1) read
 * defensively, the pack states in words, and the decision tail's client-side
 * filters. Everything in the answer is text from the server's configuration
 * or from the decision log (visitor-controlled paths and hosts): it is
 * shown as text, never as markup or links.
 */

import type { RulePackDecisionRow, RulePackEntry, RulePackLicense, RulePackVhost, RulePacksResponse } from "$lib/api/types";

/** The only JSON schema this page reads. */
export const RULE_PACKS_SCHEMA = 1;

export type PackTone = "success" | "warning" | "error" | "neutral";

export interface PackStateInfo {
  label: string;
  tone: PackTone;
  explain: string;
}

/** A pack file's load state in words; an unknown state is shown as it came. */
export function packStateInfo(state: string | undefined, hasId: boolean): PackStateInfo {
  switch (state) {
    case "loaded":
      return { label: "loaded", tone: "success", explain: "The pack is loaded and in use." };
    case "failed-keeping-earlier":
      return {
        label: "failed, keeping earlier",
        tone: "warning",
        explain: "The last reload failed; the previously loaded version stays in use.",
      };
    case "refused":
      return { label: "refused", tone: "error", explain: "The pack was refused and is not in use." };
    case "duplicate-id":
      return {
        label: "duplicate id",
        tone: "warning",
        explain: "An earlier file of this scope already holds a pack with this id, so this file is not used.",
      };
    case "none":
      return hasId
        ? { label: "not loaded", tone: "neutral", explain: "No pack is loaded from this file." }
        : {
            label: "not read by this process",
            tone: "neutral",
            explain:
              "The web server runs several processes, and each reads the pack file on its first page. The process that answered this page has not read it yet; others may have.",
          };
    default:
      return { label: state || "unknown", tone: "neutral", explain: "" };
  }
}

export interface RulePacksView {
  scope: string;
  host: string;
  generatedAt: string;
  filterEnabled: boolean;
  files: string[];
  mode: string;
  requireSigned: boolean;
  packs: PackView[];
  /** Whole-server page: the virtual hosts that configure rule packs (empty on a per-host page). */
  vhosts: VhostView[];
  overlapWarnings: string[];
  counters: Array<{ name: string; value: number }> | null;
  log: {
    date: string;
    pack: string | null;
    limit: number;
    status: string;
    error: string | null;
    rows: RulePackDecisionRow[];
  };
  /** Files are configured but the process that answered has not read any of them yet: poll again. */
  notLoadedYet: boolean;
  /** Of those, the decision log shows the pack in use by the server's other processes. */
  notLoadedYetInUse: boolean;
  /** No pack file is configured at all. */
  noneConfigured: boolean;
}

export interface VhostView {
  host: string;
  filterEnabled: boolean;
  mode: string;
  requireSigned: boolean;
  files: string[];
  packs: PackView[];
}

export interface PackView {
  position: number;
  file: string;
  state: PackStateInfo;
  rawState: string;
  id: string | null;
  version: string | null;
  publisher: string | null;
  keyId: string | null;
  sha256: string | null;
  lastEventAt: string | null;
  lastError: string | null;
  warnings: string[];
  license: { label: string; expires: string | null; terms: string | null } | null;
  /** For a file the answering process has not read: what the shared decision log says about it. */
  evidence: PackEvidence | null;
}

/** What today's decision log shows of a pack whose file the answering process has not read. */
export interface PackEvidence {
  id: string;
  version: string | null;
  /** Decisions of this pack among the rows read. */
  decisions: number;
  /** The newest of them (ISO time), or null. */
  latestAt: string | null;
  /** The read stopped at its limit, so the log may hold more decisions than `decisions`. */
  atLeast?: boolean;
}

/** How recent a logged decision must be for the page to say a pack is in use now. */
export const IN_USE_RECENT_MS = 5 * 60_000;

const str = (v: unknown): string | null => (typeof v === "string" ? v : null);
const strings = (v: unknown): string[] => (Array.isArray(v) ? v.filter((x): x is string => typeof x === "string") : []);

function licenseView(l: RulePackLicense | null | undefined): PackView["license"] {
  if (l === null || l === undefined || typeof l !== "object") return null;
  return { label: str(l.label) ?? "", expires: str(l.expires), terms: str(l.terms) };
}

function packView(p: RulePackEntry, index: number): PackView {
  const id = str(p.id);
  return {
    position: typeof p.position === "number" ? p.position : index,
    file: str(p.file) ?? "",
    state: packStateInfo(str(p.state) ?? undefined, id !== null),
    rawState: str(p.state) ?? "",
    id,
    version: str(p.version),
    publisher: str(p.publisher),
    keyId: str(p.key_id),
    sha256: str(p.sha256),
    lastEventAt: str(p.last_event_at),
    lastError: str(p.last_error),
    warnings: strings(p.warnings),
    license: licenseView(p.license),
    evidence: null,
  };
}

function vhostView(v: RulePackVhost): VhostView {
  const packs = (Array.isArray(v.packs) ? v.packs : []).map(packView);
  return {
    host: str(v.host) ?? "",
    filterEnabled: v.filter_enabled === true,
    mode: str(v.rule_pack_mode) ?? "",
    requireSigned: v.rule_pack_require_signed === true,
    files: packs.map((p) => p.file),
    packs,
  };
}

/**
 * A virtual host as the page names it. The module names a host by its
 * configured name and port, and port 0 stands for "no port given", so
 * ":0" is left out; any other port is kept.
 */
export function shownHost(host: string): string {
  return host.endsWith(":0") ? host.slice(0, -2) : host;
}

/** A host name as decision rows carry it: no port, lower case. */
function bareHost(host: string): string {
  return shownHost(host).replace(/:\d+$/, "").toLowerCase();
}

/**
 * The decision log is shared by all server processes, so it can show a pack
 * in use that the process answering this page has not read. `rows` are the
 * rows that can only come from the file in question (see the caller); the
 * newest row names the pack and its version.
 */
export function packEvidence(rows: readonly RulePackDecisionRow[]): PackEvidence | null {
  let newest: RulePackDecisionRow | null = null;
  let newestMs = -Infinity;
  let count = 0;
  for (const r of rows) {
    if (typeof r.pack_id !== "string" || r.pack_id === "") continue;
    count += 1;
    const ms = typeof r.at === "string" ? Date.parse(r.at) : NaN;
    const t = Number.isFinite(ms) ? ms : typeof r.ts_ms === "number" ? r.ts_ms : -Infinity;
    if (newest === null || t > newestMs) {
      newest = r;
      newestMs = t;
    }
  }
  if (newest === null) return null;
  // Rows of more than one pack id cannot be put down to one file.
  if (rows.some((r) => typeof r.pack_id === "string" && r.pack_id !== "" && r.pack_id !== newest!.pack_id)) return null;
  return {
    id: newest.pack_id as string,
    version: typeof newest.pack_version === "string" && newest.pack_version !== "" ? newest.pack_version : null,
    decisions: count,
    latestAt: typeof newest.at === "string" ? newest.at : null,
  };
}

/**
 * The state of an unread file that the decision log shows used. The log is
 * today's and may predate a restart or a replaced file, so the pack is said
 * to be in use only when its latest decision is a few minutes old at most
 * (`nowMs`); otherwise it was used today.
 */
function usedState(e: PackEvidence, nowMs: number): PackStateInfo {
  const latestMs = e.latestAt === null ? NaN : Date.parse(e.latestAt);
  const recent = Number.isFinite(latestMs) && nowMs - latestMs <= IN_USE_RECENT_MS;
  const n = `${e.atLeast ? "at least " : ""}${e.decisions === 1 ? "1 decision" : `${e.decisions.toLocaleString("en-US")} decisions`}`;
  const unread = "The process that answered this page has not read the file yet, so the pack's details are not shown.";
  return recent
    ? { label: "in use", tone: "success", explain: `Other processes of the web server are using it: today's decision log holds ${n} of ${e.id}, the latest within the last few minutes. ${unread}` }
    : { label: "used today", tone: "success", explain: `Today's decision log holds ${n} of ${e.id}. ${unread}` };
}

/**
 * Gives an unread pack the decision log's evidence: only when its scope has
 * exactly that one file (so a row cannot belong to another file), from the
 * rows `rows` of that scope.
 */
function withEvidence(packs: PackView[], rows: readonly RulePackDecisionRow[], read: EvidenceRead): PackView[] {
  if (packs.length !== 1) return packs;
  const p = packs[0]!;
  if (p.rawState !== "none" || p.id !== null) return packs;
  const found = packEvidence(rows);
  if (found === null) return packs;
  const e = read.limit > 0 && read.rows.length >= read.limit ? { ...found, atLeast: true } : found;
  return [{ ...p, evidence: e, state: usedState(e, read.nowMs) }];
}

/** The decision-log read the evidence comes from: its rows, its limit and the answer's time. */
interface EvidenceRead {
  rows: readonly RulePackDecisionRow[];
  limit: number;
  nowMs: number;
}

/**
 * The status as the page shows it; throws on a schema this page does not
 * know. `evidenceFrom` is the default read's decisions (no pack chosen): a
 * read of one chosen pack's log holds no rows of the others, so it is no
 * evidence about their files. Omitted, the answer's own rows are used.
 */
export function rulePacksView(
  raw: RulePacksResponse,
  evidenceFrom?: { rows: readonly RulePackDecisionRow[]; limit: number },
): RulePacksView {
  if (raw.schema !== RULE_PACKS_SCHEMA) {
    throw new Error(`unsupported Rule packs status schema ${String(raw.schema)}`);
  }
  const cfg = raw.configuration ?? {};
  const files = strings(cfg.rule_pack_files);
  const d = raw.decisions ?? {};
  const rows: RulePackDecisionRow[] = Array.isArray(d.rows) ? d.rows : [];
  const rawVhosts = (Array.isArray(raw.vhosts) ? raw.vhosts : []).map(vhostView);
  const generated = Date.parse(str(raw.generated_at) ?? "");
  const read: EvidenceRead = {
    rows: evidenceFrom?.rows ?? rows,
    limit: evidenceFrom?.limit ?? (typeof d.limit === "number" ? d.limit : 0),
    nowMs: Number.isFinite(generated) ? generated : Date.now(),
  };
  const rowHost = (r: RulePackDecisionRow) => (typeof r.host === "string" ? r.host.toLowerCase() : "");
  // The scope's own packs: on a per-host page every row is the host's. On the
  // whole-server page a row names the host the visitor asked for, which for a
  // host reached by an alias is not the name the host list carries, so a row
  // is put down to the server's own file only when no host configures packs
  // of its own.
  const ownPacks = (Array.isArray(raw.packs) ? raw.packs : []).map(packView);
  const packs = rawVhosts.some((v) => v.files.length > 0) ? ownPacks : withEvidence(ownPacks, read.rows, read);
  const vhosts = rawVhosts.map((v) => ({
    ...v,
    host: shownHost(v.host),
    packs: withEvidence(v.packs, read.rows.filter((r) => rowHost(r) === bareHost(v.host)), read),
  }));
  const counters =
    raw.counters !== null && typeof raw.counters === "object"
      ? Object.entries(raw.counters)
          .filter((e): e is [string, number] => typeof e[1] === "number")
          .sort((a, b) => (a[0] < b[0] ? -1 : a[0] > b[0] ? 1 : 0))
          .map(([name, value]) => ({ name, value }))
      : null;
  return {
    scope: str(raw.scope) ?? "",
    host: str(raw.host) ?? "",
    generatedAt: str(raw.generated_at) ?? "",
    filterEnabled: cfg.filter_enabled === true,
    files,
    mode: str(cfg.rule_pack_mode) ?? "",
    requireSigned: cfg.rule_pack_require_signed === true,
    packs,
    vhosts,
    overlapWarnings: strings(raw.overlap_warnings),
    counters,
    log: {
      date: str(d.date) ?? "",
      pack: str(d.pack),
      limit: typeof d.limit === "number" ? d.limit : 0,
      status: str(d.status) ?? "ok",
      error: str(d.error),
      rows,
    },
    notLoadedYet: files.length > 0 && packs.length > 0 && packs.every((p) => p.rawState === "none" && p.id === null),
    notLoadedYetInUse: packs.length > 0 && packs.every((p) => p.evidence !== null),
    noneConfigured: files.length === 0 && vhosts.length === 0,
  };
}

/** The pack ids the tail can be read from, once each, in load order (the server's packs, then each virtual host's). */
export function tailPackOptions(packs: readonly PackView[], vhosts: readonly VhostView[] = []): string[] {
  const out: string[] = [];
  for (const p of [...packs, ...vhosts.flatMap((v) => v.packs)]) {
    const id = p.id ?? p.evidence?.id ?? null;
    if (id !== null && !out.includes(id)) out.push(id);
  }
  return out;
}

export interface TailFilters {
  /** Rows of this pack id; "" matches every row. */
  pack: string;
  action: string;
  reason: string;
  /** A substring of the rule name, case-insensitive; "" matches every row. */
  rule: string;
  /** Rows of this host (the host lens); null matches every row. */
  host: string | null;
}

export const NO_FILTERS: TailFilters = { pack: "", action: "", reason: "", rule: "", host: null };

export function filterRows(rows: readonly RulePackDecisionRow[], f: TailFilters): RulePackDecisionRow[] {
  const rule = f.rule.trim().toLowerCase();
  return rows.filter(
    (r) =>
      (f.pack === "" || r.pack_id === f.pack) &&
      (f.action === "" || r.action === f.action) &&
      (f.reason === "" || r.reason === f.reason) &&
      (rule === "" || (r.rule ?? "").toLowerCase().includes(rule)) &&
      (f.host === null || (r.host ?? "").toLowerCase() === f.host),
  );
}

/** The distinct non-empty values of one row field, sorted, for a filter's choices. */
export function distinctValues(rows: readonly RulePackDecisionRow[], key: "pack_id" | "action" | "reason"): string[] {
  const set = new Set<string>();
  for (const r of rows) {
    const v = r[key];
    if (typeof v === "string" && v !== "") set.add(v);
  }
  return [...set].sort();
}

/** Why the tail has no rows, in words; null when the log was read. */
export function tailStatusText(status: string, error: string | null): string | null {
  switch (status) {
    case "ok":
      return null;
    case "missing":
      return "No decision log exists for this day yet.";
    case "log_dir_not_set":
      return "The decision log is off: LogDir is not set.";
    case "no_pack_file":
      return "No rule pack file is configured, so there is no decision log.";
    case "error":
      return `The decision log could not be read${error ? `: ${error}` : "."}`;
    default:
      return `Decision log status: ${status}.`;
  }
}

/** A server-rendered page link (`href` from serverPageHref) with the given query parameters; empty ones are left out. */
export function withQuery(href: string, params: Record<string, string | null | undefined>): string {
  const q = new URLSearchParams();
  for (const [k, v] of Object.entries(params)) if (v) q.set(k, v);
  const text = q.toString();
  return text === "" ? href : `${href}?${text}`;
}

/** A counter of the answer, 0 when it is missing. */
export function counterValue(view: RulePacksView, name: string): number {
  return view.counters?.find((c) => c.name === name)?.value ?? 0;
}

const countOf = (n: number, one: string, many: string) => `${n.toLocaleString("en-US")} ${n === 1 ? one : many}`;

export interface RulePacksLead {
  /** What is configured: "1 pack file on 1 host, in report mode." */
  configured: string;
  /** What the packs did, from the counters: null when the answer has none. */
  effect: string | null;
}

/** Whose counters a per-host page shows when the server keeps one set for all hosts. */
export const ONE_SET_OF_COUNTERS = "this server keeps one set of counters, not one per host";

/**
 * The page's first line: what is configured, then what it did. The counters
 * count since the web server started, for the whole server or for this host
 * (`isGlobal`), and for the whole server on a per-host page of a server that
 * does not count per host (`perHostStatistics` false); a page evaluated by two
 * packs counts twice.
 */
export function rulePacksLead(view: RulePacksView, isGlobal: boolean, perHostStatistics?: boolean): RulePacksLead | null {
  const ownFiles = view.files.length;
  const hosts = view.vhosts.filter((v) => v.files.length > 0);
  const hostFiles = hosts.reduce((n, v) => n + v.files.length, 0);
  const total = ownFiles + hostFiles;
  if (total === 0) return null;
  const modes = new Set<string>();
  if (ownFiles > 0 && view.mode) modes.add(view.mode);
  for (const v of hosts) if (v.mode) modes.add(v.mode);
  const where: string[] = [];
  if (ownFiles > 0) where.push(isGlobal ? "for the whole server" : "for this host");
  if (hosts.length === 1) where.push(`on ${hosts[0]!.host}`);
  else if (hosts.length > 1) where.push(`on ${hosts.length} hosts`);
  const mode =
    modes.size === 1 ? `, in ${[...modes][0]} mode` : modes.size > 1 ? `, in ${[...modes].sort().join(" and ")} modes` : "";
  const configured = `${countOf(total, "pack file", "pack files")} ${where.join(" and ")}${mode}.`;

  if (view.counters === null) return { configured, effect: null };
  const evaluated = counterValue(view, "rule_pack_pages_evaluated");
  const scopeText = isGlobal
    ? "since the web server started or reloaded"
    : perHostStatistics === false
      ? `for the whole server since the web server started or reloaded (${ONE_SET_OF_COUNTERS})`
      : "on this host since the web server started or reloaded";
  if (evaluated === 0) {
    // The counters are this process's view since start; the decision log is every process's, today.
    const logged = view.log.rows.length;
    if (logged > 0) {
      const atLeast = view.log.limit > 0 && logged >= view.log.limit ? "at least " : "";
      return {
        configured,
        effect: `The counters show no page evaluated ${scopeText}; the decision log below holds ${atLeast}${countOf(logged, "decision", "decisions")}.`,
      };
    }
    return { configured, effect: `No page evaluated ${scopeText}.` };
  }
  const would = counterValue(view, "rule_pack_decisions_would_apply");
  const wouldPages = counterValue(view, "rule_pack_pages_would_modify");
  const applied = counterValue(view, "rule_pack_decisions_applied");
  const appliedPages = counterValue(view, "rule_pack_pages_modified");
  const parts: string[] = [];
  if (applied > 0) parts.push(`${countOf(applied, "change", "changes")} applied, on ${countOf(appliedPages, "page", "pages")}`);
  if (would > 0) parts.push(`${countOf(would, "change", "changes")} would apply, on ${countOf(wouldPages, "page", "pages")}`);
  if (applied === 0 && would > 0) parts.push("none applied");
  if (parts.length === 0) parts.push("no rule changed a page or would have");
  return { configured, effect: `${countOf(evaluated, "page", "pages")} evaluated ${scopeText}: ${parts.join("; ")}.` };
}

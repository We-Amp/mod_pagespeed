// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.

// One name per thing. The console's copy lives in string tables and page
// templates; this reads all of it and fails on the names the console used
// to have, and on a documentation link that does not come from the one table
// of links. It is a list of retired names: it cannot catch a synonym nobody
// has used yet.
//
// Style rules for the console's copy (the checks below pin the ones a test
// can read):
// - Sentence case; no colon after a field label; no question as a heading.
// - A figure comes before its caveat.
// - Option names are set in mono and never translated.
// - No raw HTTP or exception text outside "Technical details".
// - "…", never three dots; "Try again" after a failure, "Refresh" for a
//   read on request.
//
// Two scopes are read. "Source" is every file's text without comments (the
// older checks). "Copy" is what can reach a reader: the text and the
// reader-facing attributes of every .svelte template, the string literals in
// its script, and the string literals of the named copy modules below. Other
// .ts literals are not copy: protocol strings (`site`, `hostname`, error
// codes) cannot be told from words there.

import { readFileSync, readdirSync, statSync } from "node:fs";
import { dirname, join, relative } from "node:path";
import { fileURLToPath } from "node:url";
import { describe, expect, it } from "vitest";
import { ALERT_RULES } from "$lib/alerts";
import { routes } from "$lib/routes";
import { optimizerAbsenceText, type OptimizerAbsence } from "$lib/utils/daemon";
import { CURATED_CHARTS } from "$lib/utils/graphs-curated";
import { DOCS, DOCS_BASE, DOCS_URL, WEBSITE } from "./product-facts-console";
import { SPLIT_TEXT } from "./split-text";
import { COLUMNS, TERMS, UNUSABLE_RESOURCES } from "./terms";

const SRC = join(dirname(fileURLToPath(import.meta.url)), "..", "..");

function sourceFiles(dir: string): string[] {
  const out: string[] = [];
  for (const name of readdirSync(dir)) {
    const path = join(dir, name);
    if (statSync(path).isDirectory()) out.push(...sourceFiles(path));
    else if (/\.(svelte|ts|mjs)$/.test(name) && !/\.test\.ts$/.test(name) && !/\.d\.(ts|mts)$/.test(name)) out.push(path);
  }
  return out;
}

/**
 * The module's own log line, quoted so a finding can recognise it: the
 * module's words, not the console's.
 */
const QUOTED_LOG_LINE = /export const VOLUME_GENERATION_TEMPLATE =[\s\S]*?;\n/;

/** About's map of the earlier console's page names ("Message History"): quoted to say where each went. */
const OLD_PAGE_NAMES = /const OLD_CONSOLE_PAGES\b[\s\S]*?\];\n/;

/** The text with every match of a pattern removed, again until none is left. */
function stripAll(text: string, pattern: RegExp): string {
  let previous: string;
  do {
    previous = text;
    text = text.replace(pattern, "");
  } while (text !== previous);
  return text;
}

/** A file's copy: its text without comments, so only what can reach the page is read. */
function copyOf(path: string): string {
  const text = readFileSync(path, "utf8").replace(QUOTED_LOG_LINE, "").replace(OLD_PAGE_NAMES, "");
  return stripAll(stripAll(text, /<!--[\s\S]*?-->/g), /\/\*[\s\S]*?\*\//g)
    .replace(/^\s*\/\/.*$/gm, "")
    .replace(/\s\/\/ .*$/gm, "");
}

const FILES = sourceFiles(SRC).map((path) => ({ name: relative(SRC, path), copy: copyOf(path) }));

/** The files whose copy matches, as "file: matched text". */
function uses(pattern: RegExp, skip: readonly string[] = []): string[] {
  const hits: string[] = [];
  for (const file of FILES) {
    if (skip.includes(file.name)) continue;
    const match = pattern.exec(file.copy);
    if (match !== null) hits.push(`${file.name}: ${match[0]}`);
  }
  return hits;
}

/** The .ts modules whose string literals are copy. */
const COPY_MODULES = [
  "lib/alerts.ts",
  "lib/data/split-text.ts",
  "lib/data/stat-descriptions.ts",
  "lib/data/terms.ts",
  "lib/shortcuts.ts",
  "lib/utils/config-scope.ts",
  "lib/utils/daemon.ts",
  "lib/utils/delivered.ts",
  "lib/utils/format.ts",
  "lib/utils/html-cache.ts",
  "lib/utils/load-error.ts",
  "lib/utils/message-groups.ts",
  "lib/utils/not-optimized.ts",
  "lib/utils/overview.ts",
  "lib/utils/page-header.ts",
  "lib/utils/savings.ts",
  "lib/utils/serve-savings.ts",
  "lib/utils/since.ts",
  "lib/utils/url-detail.ts",
  "lib/utils/url-inspect.ts",
];

const LITERAL = /"(?:[^"\\\n]|\\.)*"|'(?:[^'\\\n]|\\.)*'|`(?:[^`\\]|\\.)*`/g;

/** A regular expression literal, which may hold a quote of its own. */
const REGEX_LITERAL = /(?<=[=(,:!&|?;]\s*)\/(?![*/])(?:\\.|\[(?:\\.|[^\]\n])*\]|[^/\\\n[])+\/[dgimsuy]*/g;

/** The string literals of some code, without their quotes. Import paths are not copy. */
function literals(code: string): string[] {
  return (code.replace(REGEX_LITERAL, "").match(LITERAL) ?? [])
    .map((s) => s.slice(1, -1))
    .filter((s) => !s.startsWith("$lib/") && !s.startsWith("./"));
}

/** What of a file can reach a reader: see the header. */
function readerText(name: string, code: string): string[] {
  if (!name.endsWith(".svelte")) return literals(code);
  const out: string[] = [];
  const markup = code
    .replace(/<script[\s\S]*?<\/script>/g, (script) => {
      out.push(...literals(script));
      return "";
    })
    .replace(/<style[\s\S]*?<\/style>/g, "");
  for (const m of markup.matchAll(/\b(?:aria-label|title|placeholder|alt|label|detail)="([^"]*)"/g)) out.push(m[1]);
  for (const segment of markup.replace(/<[^>]*>/g, "\n").split("\n")) {
    const plain = segment.replace(/\{[^}]*\}/g, " ").replace(/\s+/g, " ").trim();
    if (plain !== "") out.push(plain);
    for (const expression of segment.match(/\{[^}]*\}/g) ?? []) out.push(...literals(expression));
  }
  return out;
}

const COPY = FILES.filter((f) => f.name.endsWith(".svelte") || COPY_MODULES.includes(f.name)).map((f) => ({
  name: f.name,
  text: readerText(f.name, f.copy),
}));

/** Every piece of copy that matches, as "file: text"; `skip` names files read as quotes, not as the console's words. */
function says(pattern: RegExp, skip: readonly string[] = []): string[] {
  const hits: string[] = [];
  for (const file of COPY) {
    if (skip.includes(file.name)) continue;
    for (const text of file.text) if (pattern.test(text)) hits.push(`${file.name}: ${text}`);
  }
  return hits;
}

/** The names each glossary term replaced. A banned entry is a whole phrase, so ordinary words still pass. */
const RETIRED: readonly { use: string; banned: readonly RegExp[] }[] = [
  { use: "the module", banned: [/\bPageSpeed\b/, /\bthis server's (figure|optimized)\b/] },
  { use: "the web server", banned: [/\bthe server process\b/i] },
  { use: "optimizer cache", banned: [/\boptimizer's cache\b/i] },
  { use: "URL index", banned: [/\bcached-URL index\b/i, /\bURL list\b/] },
  {
    use: TERMS.savedByModule,
    banned: [/Saved by this server/i, /Saved in delivery/i, /Delivered savings/i, /Optimized by this server/i],
  },
  { use: TERMS.savedByOptimizerCache, banned: [/Optimizer cache serves/i, /Answered from the optimizer cache/i, /Saved by the optimizer's cache/i] },
  { use: TERMS.rewriteTimeSavings, banned: [/Saved at rewrite time/i] },
  { use: TERMS.servedOptimized, banned: [/Optimized and served/i] },
  { use: UNUSABLE_RESOURCES, banned: [/Resources not usable for optimization/i] },
  { use: "Original / Sent / Saved / Saved %", banned: [/^(Of original|Served|Change)$/] },
  { use: "response, request", banned: [/\b(a|one|per|every|each|no) serves?\b(?!-)/i, /\bserves (recorded|counted|per host|without)\b/i, /^Hits$/] },
  { use: "counter", banned: [/\bvariables?\b/i] },
  { use: "finding, note", banned: [/\balerts?\b/i] },
  { use: "variant", banned: [/\b(an|the|optimized|stored) alternates?\b/i] },
  { use: "record", banned: [/\bsentinels?\b/i, /\btombstones?\b/i] },
  { use: TERMS.onHold, banned: [/\bcooldowns?\b/i] },
  { use: "in progress", banned: [/\bin[- ]flight\b/i] },
  { use: TERMS.notConnected, banned: [/\bReconnecting\b/] },
  { use: "This view is turned off.", banned: [/Not available on this console/i] },
  { use: "on / off", banned: [/\b(is|are|was|not) (enabled|disabled)\b/i, /^(Enabled|Disabled)$/] },
  { use: TERMS.tooEarly, banned: [/\bwarming up\b/i, /\bnot meaningful yet\b/i] },
  { use: "module log, optimizer log", banned: [/\bmodule's messages\b/i, /\bModule messages\b/, /\bretained messages\b/i, /\boptimizer's log\b/i] },
  { use: "purge", banned: [/\binvalidat(e|es|ed|ion|ions)\b/i, /\bflush(es|ed)?\b/i] },
  { use: TERMS.tryAgain, banned: [/\bRetry now\b/i] },
  { use: "…", banned: [/[A-Za-z]\.\.\.(?![\w(])/] },
  // Scope has two terms. The word "site" itself stays ("this site's pages", the optimizer's per-site partition).
  {
    use: "whole server",
    banned: [/\bserver-wide\b/i, /\baggregate\b/i, /\bprocess-wide\b/i, /\ball virtual hosts\b/i, /\bGlobal\b|\bglobal (console|configuration|statistics|figures)\b/],
  },
  { use: "this host", banned: [/\bvirtual hosts?\b/i, /^This site$/, /\bthis site's (configuration|counters|text)\b/i, /\bThis site: /] },
];

describe("the console's vocabulary", () => {
  it("reads every page and string table", () => {
    const names = FILES.map((f) => f.name);
    expect(names).toContain("pages/Overview.svelte");
    expect(names).toContain("lib/alerts.ts");
    expect(names).toContain("lib/data/stat-descriptions.ts");
    expect(names.length).toBeGreaterThan(60);
    // Every named copy module exists, and the templates are read as copy.
    for (const name of COPY_MODULES) expect(names, name).toContain(name);
    expect(COPY.filter((f) => f.name.endsWith(".svelte")).length).toBeGreaterThan(40);
    expect(says(/^Savings$/)).not.toEqual([]);
    // About is read like every page; only its map of the old page names is left out.
    expect(readFileSync(join(SRC, "pages/About.svelte"), "utf8")).toMatch(OLD_PAGE_NAMES);
    expect(says(/^What this console shows$/)).toContain("pages/About.svelte: What this console shows");
  });

  for (const { use, banned } of RETIRED) {
    it(`says "${use}"`, () => {
      for (const pattern of banned) expect(says(pattern), String(pattern)).toEqual([]);
    });
  }

  it("lists the retired names it holds", () => {
    expect(RETIRED.flatMap((r) => r.banned)).toHaveLength(50);
  });

  it("calls the optimizer by one name", () => {
    expect(uses(/optimizer worker/i)).toEqual([]);
    expect(uses(/\bthe worker\b|\bworker's\b/i)).toEqual([]);
    expect(uses(/\b(the|a|this) daemon\b/i)).toEqual([]);
    expect(uses(/\b(optimi[sz]er|pagespeed|background) daemon\b|\bdaemon's\b/i)).toEqual([]);
    expect(uses(/\b(pagespeed|optimi[sz]er|background) worker\b/i)).toEqual([]);
    // Identifiers and the web server's own worker processes are not names for the optimizer.
    expect(uses(/daemonView|worker processes/)).not.toEqual([]);
    // The option names are the product's own and stay as they are.
    expect(uses(/DaemonVolumePath/)).not.toEqual([]);
  });

  it("calls an optimizer that is configured but silent \"not answering\"", () => {
    expect(uses(/optimizer (is )?unreachable|word: "Unreachable"|return "unreachable"|could not reach the optimizer/i, [
      // The availability value of the same name is read by code, never shown.
      "lib/utils/overview.ts",
    ])).toEqual([]);
    expect(uses(/word: "Unreachable"|optimizer unreachable/i)).toEqual([]);
    expect(ALERT_RULES.find((r) => r.id === "daemon-unreachable")?.label).toBe("Optimizer not answering");
    expect(optimizerAbsenceText("not-answering").title).toBe("Optimizer not answering");
  });

  it("names each savings figure one way, spelled out in the glossary only", () => {
    expect(TERMS.rewriteTimeSavings).toBe("Rewrite-time savings");
    expect(TERMS.savedByModule).toBe("Saved by the module");
    expect(TERMS.savedByOptimizerCache).toBe("Saved by the optimizer cache");
    expect(TERMS.countedByOptimizer).toBe("Counted by the optimizer");
    for (const term of [TERMS.rewriteTimeSavings, TERMS.savedByModule, TERMS.savedByOptimizerCache, TERMS.countedByOptimizer]) {
      expect(uses(new RegExp(term)), term).toEqual([`lib/data/terms.ts: ${term}`]);
    }
    for (const retired of [/Saved by rewriting/, /bytes saved by rewriting/i, /bytes saved by optimization/i, /module rewrite savings/i]) {
      expect(uses(retired), String(retired)).toEqual([]);
    }
    for (const retired of [
      /saved on served responses/i,
      /saved on optimizer cache serves/i,
      /saved on responses served/i,
      /optimizer cache savings/i,
      /optimizer serve savings/i,
      /\bServe savings\b/,
    ]) {
      expect(uses(retired), String(retired)).toEqual([]);
    }
  });

  it("keeps the module's two figures and the optimizer's own count apart, and each chart under its figure's name", () => {
    expect(new Set([TERMS.rewriteTimeSavings, TERMS.savedByModule, TERMS.savedByOptimizerCache, TERMS.countedByOptimizer]).size).toBe(4);
    const titles = CURATED_CHARTS.map((c) => c.title);
    expect(titles.filter((t) => t === TERMS.rewriteTimeSavings)).toHaveLength(1);
    expect(titles.filter((t) => t === TERMS.countedByOptimizer)).toHaveLength(1);
    expect(titles.filter((t) => t === TERMS.servedOptimized)).toHaveLength(1);
    expect(new Set(titles).size).toBe(titles.length);
  });

  it("says hit rate only for a cache lookup, and names the served share one way", () => {
    // Statistics describes the module's counters under the feature's own name, which is also what a reader searches for.
    const counterText = ["lib/data/stat-descriptions.ts", "lib/utils/stat-table.ts"];
    expect(uses(/(?<!cache )hit rate/i, counterText)).toEqual([]);
    expect(TERMS.htmlCacheHitRate).toBe("HTML cache hit rate");
    expect(TERMS.servedFromCache).toBe("Served from the cache");
    expect(uses(/in-place requests/i, counterText)).toEqual([]);
    expect(uses(/cacheable resource requests/i)).toEqual([]);
  });

  it("writes every table of sizes with one column set", () => {
    expect(Object.values(COLUMNS)).toEqual(["Type", "Responses", "Original", "Sent", "Saved", "Saved %"]);
  });

  it("says host filter, never lens, in what a reader sees", () => {
    expect(TERMS.hostFilter).toBe("Host filter");
    expect(uses(/host lens/i)).toEqual([]);
    expect(uses(/\((the )?lens\)|the lens is|lens is on/i)).toEqual([]);
  });

  it("asks no question in a heading", () => {
    expect(uses(/<h[1-6][^>]*>[^<{]*\?\s*<\/h[1-6]>/)).toEqual([]);
  });

  it("writes the savings split as whole sentences", () => {
    for (const text of [SPLIT_TEXT.unavailable, SPLIT_TEXT.notReported, SPLIT_TEXT.coverageNote(80)]) {
      expect(text, text).toMatch(/^[A-Z].*\.$/);
    }
    // "The split" is never left unexplained.
    expect(SPLIT_TEXT.notReported).toMatch(/compression/);
    expect(SPLIT_TEXT.unavailable).toMatch(/optimization and compression/);
  });

  it("keeps Logs with the pages every reader starts from", () => {
    expect(routes.find((r) => r.path === "#/logs")?.group).toBe("overview");
  });
});

describe("documentation links", () => {
  it("share one base on the product site", () => {
    expect(DOCS_BASE).toBe(`${WEBSITE}/docs`);
    for (const [name, href] of Object.entries(DOCS)) {
      expect(href.startsWith(`${DOCS_BASE}/`), name).toBe(true);
      expect(href, name).toMatch(/^https:\/\/[a-z.]+\/docs\/[a-z-]+\/(#[a-z-]+)?$/);
    }
    expect(DOCS_URL).toBe(DOCS.console);
  });

  it("come from the one table: findings and the optimizer status page link nowhere else", () => {
    const known: readonly string[] = Object.values(DOCS);
    for (const rule of ALERT_RULES) {
      if (rule.doc !== undefined) expect(known, rule.id).toContain(rule.doc);
    }
    const kinds: OptimizerAbsence[] = ["not-configured", "not-answering", "did-not-answer", "optimizer-outdated", "module-unsupported"];
    for (const kind of kinds) {
      const doc = optimizerAbsenceText(kind).doc;
      if (doc !== null) expect(known, kind).toContain(doc.href);
    }
  });

  it("are not spelled out anywhere else in the source", () => {
    // The product-facts files hold the site address; every other file builds on them.
    const facts = ["lib/data/product-facts.mjs", "lib/data/product-facts-console.ts"];
    expect(uses(/modpagespeed\.com/, facts)).toEqual([]);
    expect(uses(/\/1\.1\/docs/)).toEqual([]);
    expect(uses(/\/docs\//, facts)).toEqual([]);
  });
});

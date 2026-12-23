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
import { COLUMNS, DEFINITIONS, GLOSSARY, TERMS, UNUSABLE_RESOURCES, capitalize } from "./terms";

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
 * The module's own log lines, quoted so a finding can recognise them: the
 * module's words, not the console's.
 */
const QUOTED_LOG_LINE = /export const VOLUME_(?:GENERATION_TEMPLATE|MOVED_PREFIX) =[\s\S]*?;\n/g;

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
  "lib/utils/changed-defaults.ts",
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
  "lib/utils/purge-block.ts",
  "lib/utils/savings.ts",
  "lib/utils/serve-savings.ts",
  "lib/utils/since.ts",
  "lib/utils/url-detail.ts",
  "lib/utils/url-inspect.ts",
];

/** A regular expression literal, which may hold a quote of its own. */
const REGEX_LITERAL = /(?<=[=(,:!&|?;]\s*)\/(?![*/])(?:\\.|\[(?:\\.|[^\]\\\n])*\]|[^/\\\n[])+\/[dgimsuy]*/g;

/**
 * The string literals of some code, without their quotes. A template
 * literal is its text with each `${…}` as a space; the literals inside an
 * interpolation are read on their own. Import paths are not copy.
 */
function literals(code: string): string[] {
  const out: string[] = [];
  const text = code.replace(REGEX_LITERAL, "");
  for (let i = 0; i < text.length; i++) {
    const c = text[i];
    if (c !== '"' && c !== "'" && c !== "`") continue;
    const end = stringEnd(text, i);
    if (c !== "`") {
      out.push(text.slice(i + 1, end));
    } else {
      let words = "";
      for (let j = i + 1; j < end; j++) {
        if (text[j] === "\\") {
          words += text.slice(j, j + 2);
          j++;
        } else if (text[j] === "$" && text[j + 1] === "{") {
          const close = braceEnd(text, j + 1);
          out.push(...literals(text.slice(j + 2, close)));
          words += " ";
          j = close;
        } else {
          words += text[j];
        }
      }
      out.push(words);
    }
    i = end;
  }
  return out.filter((s) => !s.startsWith("$lib/") && !s.startsWith("./"));
}

/** The index of the quote that closes the string opening at `start`; a template's `${…}` is skipped whole. */
function stringEnd(text: string, start: number): number {
  const quote = text[start];
  for (let i = start + 1; i < text.length; i++) {
    const c = text[i];
    if (c === "\\") i++;
    else if (quote === "`" && c === "$" && text[i + 1] === "{") i = braceEnd(text, i + 1);
    else if (c === quote || (c === "\n" && quote !== "`")) return i;
  }
  return text.length - 1;
}

/** The index of the "}" that closes the expression opening at `start` (a "{"), past strings and nested braces. */
function braceEnd(text: string, start: number): number {
  let depth = 0;
  for (let i = start; i < text.length; i++) {
    const c = text[i];
    if (c === '"' || c === "'" || c === "`") i = stringEnd(text, i);
    else if (c === "{") depth++;
    else if (c === "}" && --depth === 0) return i;
  }
  return text.length - 1;
}

/** The index of the ">" that closes the tag opening at `start`, past quoted values and `{…}` expressions. */
function tagEnd(text: string, start: number): number {
  for (let i = start + 1; i < text.length; i++) {
    const c = text[i];
    if (c === "{") i = braceEnd(text, i);
    else if (c === '"' || c === "'") {
      // A quoted attribute value; it may hold expressions of its own.
      for (i++; i < text.length && text[i] !== c; i++) if (text[i] === "{") i = braceEnd(text, i);
    } else if (c === ">") return i;
  }
  return text.length - 1;
}

/** A run of template text: its words with each `{…}` as a space, then the literals inside the expressions. */
function words(fragment: string): string[] {
  const out: string[] = [];
  let plain = "";
  for (let i = 0; i < fragment.length; i++) {
    if (fragment[i] === "{") {
      const end = braceEnd(fragment, i);
      out.push(...literals(fragment.slice(i + 1, end)));
      plain += " ";
      i = end;
    } else {
      plain += fragment[i];
    }
  }
  plain = plain.replace(/\s+/g, " ").trim();
  return plain === "" ? out : [plain, ...out];
}

/**
 * The code without each `<tag …>…</tag>` element, each handed to `cut` as it
 * is taken out. Found by position, not by pattern, in any letter case; an
 * element left open runs to the end.
 */
function cutElements(code: string, tag: string, cut: (element: string) => void): string {
  const lower = code.toLowerCase();
  let out = "";
  let from = 0;
  for (let open = lower.indexOf(`<${tag}`, from); open !== -1; open = lower.indexOf(`<${tag}`, from)) {
    const close = lower.indexOf(`</${tag}`, open);
    const end = close === -1 ? code.length : lower.indexOf(">", close) + 1 || code.length;
    out += code.slice(from, open);
    cut(code.slice(open, end));
    from = end;
  }
  return out + code.slice(from);
}

/** Attributes a reader sees or hears. */
const READER_ATTRIBUTES = "aria-label|title|placeholder|alt|label|detail";

/**
 * What of a file can reach a reader: see the header. A template is walked,
 * not cut with a pattern: code inside a tag (`onclick={() => …}`) and inside
 * an expression (nested braces, template literals) is never read as text;
 * only the string literals of an expression in the text, or in a reader-facing
 * attribute, are.
 */
function readerText(name: string, code: string): string[] {
  if (!name.endsWith(".svelte")) return literals(code);
  const out: string[] = [];
  const markup = cutElements(
    cutElements(code, "script", (script) => out.push(...literals(script))),
    "style",
    () => {},
  );
  let start = 0;
  for (let i = 0; i < markup.length; i++) {
    const c = markup[i];
    if (c === "{") {
      i = braceEnd(markup, i);
    } else if (c === "<" && /[A-Za-z/!]/.test(markup[i + 1] ?? "")) {
      out.push(...words(markup.slice(start, i)));
      const end = tagEnd(markup, i);
      const tag = markup.slice(i, end + 1);
      for (const m of tag.matchAll(new RegExp(`(?<![\\w-])(?:${READER_ATTRIBUTES})="([^"]*)"`, "g"))) out.push(...words(m[1]));
      for (const m of tag.matchAll(new RegExp(`(?<![\\w-])(?:${READER_ATTRIBUTES})=\\{`, "g"))) {
        const open = (m.index ?? 0) + m[0].length - 1;
        out.push(...literals(tag.slice(open + 1, braceEnd(tag, open))));
      }
      i = end;
      start = end + 1;
    }
  }
  out.push(...words(markup.slice(start)));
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
  // The query parameter PageSpeed=off is the module's own token, not a name for it, and a
  // directory in a packaged path (C:\ProgramData\We-Amp\PageSpeed\…) is the install's own name.
  { use: "the module", banned: [/(?<!\\)\bPageSpeed\b(?![=\\])/, /\bthis server's (figure|optimized)\b/] },
  { use: "the web server", banned: [/\bthe server process\b/i] },
  { use: TERMS.optimizerCache, banned: [/\b(optimizer|module) cache\b/i] },
  { use: "No optimizer is configured", banned: [/no optimizer is connected/i] },
  { use: "URL index", banned: [/\bcached-URL index\b/i, /\bURL list\b/] },
  {
    use: TERMS.savedByModule,
    banned: [/Saved by this server/i, /Saved in delivery/i, /Delivered savings/i, /Optimized by this server/i],
  },
  {
    use: TERMS.savedByOptimizerCache,
    banned: [/Optimizer cache serves/i, /Answered from the optimizer cache/i, /Saved by the optimizer cache/i, /Saved by the optimizer's cache/i],
  },
  { use: TERMS.countedByOptimizer, banned: [/Counted by the optimizer\b/] },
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
  // The cache.flush file is named as it is: a file name is the product's own, never translated.
  { use: "purge", banned: [/\binvalidat(e|es|ed|ion|ions)\b/i, /(?<!cache\.)\bflush(es|ed)?\b/i] },
  { use: TERMS.tryAgain, banned: [/\bRetry now\b/i] },
  { use: "…", banned: [/[A-Za-z]\.\.\.(?![\w(])/] },
  // Scope has two terms. The word "site" itself stays ("this site's pages", the optimizer's per-site partition).
  {
    use: "whole server",
    banned: [/\bserver-wide\b/i, /\baggregate\b/i, /\bprocess-wide\b/i, /\ball virtual hosts\b/i, /\bGlobal\b|\bglobal (console|configuration|statistics|figures)\b/],
  },
  { use: "Per-host statistics are off, so", banned: [/\bIf per-host statistics are off\b/i] },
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

  it("reads a template's words, not the code in its tags and expressions", () => {
    const template = [
      '<script lang="ts">const label = "Script word";</script>',
      '<button onclick={() => flush()} aria-label="Named button" title={busy ? "Busy title" : "Idle title"}>Press {n > 1 ? "them" : "it"}</button>',
      "<p>{`Sent ${count === 1 ? \"one\" : `${count} {braced}`}`} then text</p>",
      '<li class={x ? "on-class" : ""} data-testid="row-{id}">Row</li>',
    ].join("\n");
    const text = readerText("x.svelte", template);
    expect(text).toEqual(expect.arrayContaining(["Script word", "Named button", "Busy title", "Idle title", "Press", "them", "it", "then text", "Row"]));
    expect(text.some((t) => t.includes("one"))).toBe(true);
    for (const code of ["flush", "=>", "on-class", "row-", "braced}`}"]) {
      expect(text.filter((t) => t.includes(code)), code).toEqual([]);
    }
    // Over every template: no piece of copy is a handler or other code from inside a tag.
    const templates = COPY.filter((f) => f.name.endsWith(".svelte"));
    expect(templates.flatMap((f) => f.text.filter((t) => /=>/.test(t)).map((t) => `${f.name}: ${t}`))).toEqual([]);
  });

  for (const { use, banned } of RETIRED) {
    it(`says "${use}"`, () => {
      for (const pattern of banned) expect(says(pattern), String(pattern)).toEqual([]);
    });
  }

  it("lists the retired names it holds", () => {
    expect(RETIRED.flatMap((r) => r.banned)).toHaveLength(54);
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
    expect(TERMS.savedByOptimizerCache).toBe("From the optimizer's cache");
    expect(TERMS.countedByOptimizer).toBe("The optimizer's own count");
    for (const term of [TERMS.rewriteTimeSavings, TERMS.savedByModule, TERMS.savedByOptimizerCache, TERMS.countedByOptimizer]) {
      expect(uses(new RegExp(term)), term).toEqual([`lib/data/terms.ts: ${term}`]);
    }
    for (const retired of [/Saved by rewriting/, /bytes saved by rewriting/i, /bytes saved by optimization/i, /module rewrite savings/i]) {
      expect(uses(retired), String(retired)).toEqual([]);
    }
    for (const retired of [
      /saved on served responses/i,
      /saved on serves from the optimizer's cache/i,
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
    // The module's chart is what it delivered, beside the optimizer's: never the rewrite-time count.
    expect(titles.filter((t) => t === TERMS.rewriteTimeSavings)).toHaveLength(0);
    expect(titles.filter((t) => t === TERMS.savedByModule)).toHaveLength(1);
    // A cache is graphed as what it found, under its feature's name, never as a pooled hit rate.
    expect(titles.filter((t) => /HTTP cache hit rate|Memory cache hit rate/i.test(t))).toEqual([]);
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

  it("names the two stores by what owns them, and each feature's figure by its own base", () => {
    expect(TERMS.optimizerCache).toBe("the optimizer's cache");
    expect(TERMS.moduleCache).toBe("the module's cache");
    expect(TERMS.theCache).toBe("the cache");
    expect([TERMS.inPlaceOptimization, TERMS.rewriteCache]).toEqual(["In-place optimization", "Rewrite cache"]);
    expect([TERMS.storedPage, TERMS.optimizedFiles, TERMS.rewriteResults, TERMS.rewrittenFiles]).toEqual([
      "stored page",
      "optimized files",
      "rewrite results",
      "rewritten files",
    ]);
    expect([TERMS.pagesServedFromCache, TERMS.filesServedFromCache]).toEqual([
      "Pages served from the cache",
      "Files served from the cache",
    ]);
    expect([TERMS.notEligible, TERMS.storedAfterFetch, TERMS.knownAiAgents]).toEqual([
      "Not eligible",
      "Stored after a fetch",
      "Known AI agents (by User-Agent)",
    ]);
    // The HTML cache's whole has one noun and one definition.
    expect(TERMS.htmlPagesAnswered).toBe("HTML pages answered");
    expect(DEFINITIONS.htmlPagesAnswered).toBe("Complete HTML responses with status 200. Markdown answers are not counted.");
    // "The cache" names no store, so it never carries a rate.
    expect(says(/the cache('s)? (hit )?rate/i)).toEqual([]);
    // A store's cache file is named only where the file is the subject (the Storage view).
    expect(says(/(optimizer|module)'s cache file/i)).toEqual([]);
  });

  it("says what the rewrite cache is in one glossary line", () => {
    expect(GLOSSARY.rewriteCache).toBe(
      "Rewrite cache: the module's cache. Its rewrite results are what the documentation calls the metadata cache; " +
        "by default they are kept in shared memory and in the cache file under `FileCachePath`.",
    );
    expect(GLOSSARY.rewriteCache.startsWith(`${TERMS.rewriteCache}: ${TERMS.moduleCache}.`)).toBe(true);
  });

  it("gives a table at most one share column", () => {
    // A block holds one share column; a cell holds one percentage.
    const share = /COLUMNS\.savedPercent|COLUMNS\.smallerBy|>Share</g;
    const wide: string[] = [];
    for (const file of FILES.filter((f) => f.name.endsWith(".svelte"))) {
      for (const head of file.copy.match(/<thead>[\s\S]*?<\/thead>/g) ?? []) {
        if ((head.match(share) ?? []).length > 1) wide.push(file.name);
      }
    }
    expect(wide).toEqual([]);
  });

  it("writes every table of sizes with one column set", () => {
    expect(Object.values(COLUMNS)).toEqual(["Type", "Responses", "Original", "Sent", "Saved", "Saved %", "Smaller by"]);
    // A size table's headers come from COLUMNS, so a renamed column moves every table.
    const spelled = /<th scope="col"(?: class="num")?>(Type|Responses|Original|Sent|Saved|Saved %|Smaller by)<\/th>|data-label="(Responses|Original|Sent|Saved|Saved %|Smaller by)"/;
    // URL detail's variant table is not a table of sizes: its "Type" is the MIME type.
    expect(uses(spelled, ["pages/UrlDetail.svelte"])).toEqual([]);
  });

  it("takes a label that is a whole glossary term from the glossary", () => {
    // A page imports the term, so renaming it in terms.ts renames it everywhere.
    const labels = [TERMS.loading, TERMS.tryAgain, TERMS.refresh, TERMS.notConnected, TERMS.urlIndex, capitalize(TERMS.onHold), capitalize(TERMS.tooEarly)];
    for (const label of labels) {
      const exact = new RegExp(`^${label.replace(/[.*+?^${}()|[\]\\]/g, "\\$&")}$`);
      expect(says(exact, ["lib/data/terms.ts"]), label).toEqual([]);
    }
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
    expect(SPLIT_TEXT.notReported).toMatch(/^[A-Z].*\.$/);
    // "The split" is never left unexplained.
    expect(SPLIT_TEXT.notReported).toMatch(/compression/);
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

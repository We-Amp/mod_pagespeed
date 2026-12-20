// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.

// One meaning for the monospace face (theme.css, beside .mono-value): a name
// an operator would type or search for. A page's own style may set the mono
// face only on a class listed here; a figure is .num, never mono.

import { readFileSync, readdirSync } from "node:fs";
import { join } from "node:path";
import { fileURLToPath } from "node:url";
import { describe, expect, it } from "vitest";

const PAGES = fileURLToPath(new URL("../pages", import.meta.url));

/** Classes that hold identifiers: options, counters, paths, URLs, keys, commits, commands, raw server text. */
const IDENTIFIER_CLASSES = new Set([
  "add-list", // Graphs: counter names to add
  "command", // Overview: a command to copy
  "config-id", // Config: option names
  "config-lines",
  "config-value",
  "control", // Graphs: a counter name's button
  "diagnostics-text", // Support: the diagnostics as text
  "entry-text", // Logs: a server log line
  "form-input", // Cache: a URL to purge
  "layer-prefix", // Cache: a cache key prefix
  "log-stream",
  "log-text",
  "mono", // Rule packs, URL detail: ids, paths, digests, content types
  "name-cell", // Statistics: counter names
  "raw-pre", // URL detail: a raw response
  "row-raw", // Histograms: the histogram's server name
  "url-cell", // URLs, Cache, Optimizer status: a URL
  "version", // Overview: the optimizer's build
]);

/** Each rule in the file's <style> block whose body sets a monospace font, as [selector, file]. */
function monoRules(file: string): [string, string][] {
  const src = readFileSync(join(PAGES, file), "utf8");
  const style = /<style[^>]*>([\s\S]*?)<\/style>/.exec(src)?.[1] ?? "";
  const out: [string, string][] = [];
  for (const m of style.replace(/\/\*[\s\S]*?\*\//g, "").matchAll(/([^{}]+)\{([^{}]*)\}/g)) {
    if (/font-family:[^;]*(--ps-font-mono|monospace)/.test(m[2])) {
      for (const sel of m[1].split(",")) out.push([sel.trim(), file]);
    }
  }
  return out;
}

describe("the numeric rule", () => {
  const rules = readdirSync(PAGES).filter((f) => f.endsWith(".svelte")).flatMap(monoRules);

  it("finds the mono rules it checks", () => {
    expect(rules.length).toBeGreaterThan(0);
  });

  it("sets the mono face in a page only on identifier classes", () => {
    const offenders = rules.filter(([sel]) => {
      const classes = [...sel.matchAll(/\.([A-Za-z0-9_-]+)/g)].map((c) => c[1]);
      // The class the rule lands on is the selector's last compound's class.
      const last = sel.split(/\s+|>/).filter(Boolean).at(-1) ?? "";
      const own = [...last.matchAll(/\.([A-Za-z0-9_-]+)/g)].map((c) => c[1]);
      return classes.length === 0 || !own.some((c) => IDENTIFIER_CLASSES.has(c));
    });
    expect(offenders.map(([sel, file]) => `${file}: ${sel}`)).toEqual([]);
  });

  it("names no figure class as an identifier", () => {
    for (const c of ["num", "value-cell", "stat-value", "check-cell", "metric-value"]) expect(IDENTIFIER_CLASSES.has(c), c).toBe(false);
  });
});

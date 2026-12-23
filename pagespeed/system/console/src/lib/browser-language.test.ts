// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.

import { readFileSync, readdirSync, statSync } from "node:fs";
import { join, relative } from "node:path";
import { fileURLToPath } from "node:url";
import { describe, expect, it } from "vitest";
import { isLanguageTag, repairLanguage } from "./browser-language";

const SRC = fileURLToPath(new URL("..", import.meta.url));

function sourceFiles(dir: string): string[] {
  return readdirSync(dir).flatMap((name) => {
    const path = join(dir, name);
    if (statSync(path).isDirectory()) return sourceFiles(path);
    return /\.(svelte|ts)$/.test(name) && !name.endsWith(".test.ts") ? [path] : [];
  });
}

describe("a browser language Intl does not accept", () => {
  it("is told from a valid one", () => {
    for (const ok of ["en-US", "nl", "zh-Hant-TW", "de-DE-u-nu-latn"]) expect(isLanguageTag(ok), ok).toBe(true);
    for (const bad of ["en-US@posix", "C", "en_US", "", undefined, null]) expect(isLanguageTag(bad), String(bad)).toBe(false);
  });

  it("is replaced by one Intl takes; a valid one is left alone", () => {
    const proto = { language: "en-US@posix" };
    const odd = Object.create(proto) as { language: string };
    expect(() => new Intl.NumberFormat(odd.language)).toThrow(RangeError);
    repairLanguage(odd);
    expect(new Intl.NumberFormat(odd.language).format(1234.5)).toBe("1,234.5");

    const dutch = { language: "nl-NL" };
    repairLanguage(dutch);
    expect(dutch.language).toBe("nl-NL");
  });

  it("is repaired before any other code of the console loads", () => {
    const imports = readFileSync(join(SRC, "main.ts"), "utf8").match(/^import .*$/gm) ?? [];
    expect(imports[0]).toBe('import "$lib/browser-language";');
  });

  it("no number or date is written in the browser's own language", () => {
    // A call without a language follows the browser's: every one names "en-US" (or is a formatter that does).
    const bare = /\.toLocale(?:Date|Time)?String\(\s*(?:\)|undefined|\[\s*\])|\bIntl\.(?!getCanonicalLocales)\w+\(\s*(?:\)|undefined)/;
    const offenders = sourceFiles(SRC).filter((f) => bare.test(readFileSync(f, "utf8")));
    expect(offenders.map((f) => relative(SRC, f))).toEqual([]);
  });
});

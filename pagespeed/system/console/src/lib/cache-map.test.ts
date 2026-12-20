// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.

// The cache map: one picture with no figure, three server states, and the
// same content as a five-sentence list.

import { mkdirSync, readFileSync, writeFileSync } from "node:fs";
import { fileURLToPath } from "node:url";
import { compile } from "svelte/compiler";
import { render } from "svelte/server";
import type { Component } from "svelte";
import { beforeAll, describe, expect, it } from "vitest";
import { cacheMapLanes, cacheMapSentences, type CacheMapInUse } from "./utils/cache-map";

let CacheMap: Component<Record<string, unknown>>;

beforeAll(async () => {
  // Compiled for the server here: the unit tests run without the Svelte plugin.
  const source = readFileSync(fileURLToPath(new URL("./CacheMap.svelte", import.meta.url)), "utf8")
    .replace(/from "\$lib\/utils\/cache-map"/, `from "${fileURLToPath(new URL("./utils/cache-map.ts", import.meta.url))}"`);
  const { js } = compile(source, { generate: "server", filename: "CacheMap.svelte" });
  const dir = fileURLToPath(new URL("../../node_modules/.cache/console-unit/", import.meta.url));
  mkdirSync(dir, { recursive: true });
  const file = `${dir}CacheMap.js`;
  writeFileSync(file, js.code);
  CacheMap = (await import(/* @vite-ignore */ file)).default;
});

const HTML_OFF: CacheMapInUse = { htmlCache: false, optimizer: true, inPlace: true };
const NO_OPT_IN_PLACE: CacheMapInUse = { htmlCache: false, optimizer: false, inPlace: true };
const NO_OPT_OFF: CacheMapInUse = { htmlCache: false, optimizer: false, inPlace: false };

const S3 = "While rewriting, the module looks up earlier rewrite results, by default in memory first, then on disk.";
const S4 =
  "A CSS, JavaScript or image request is answered with an optimized copy, or the stored original, when the optimizer's cache has one, and by the origin when it does not.";
const HTML_OFF_1 = "The HTML cache is not in use on this server, so the origin answers every HTML page request.";
const HTML_OFF_2 = "The module rewrites the page, and the web server compresses and sends it.";
const MODULE_ONLY_5 = "Rewrite results and rewritten files are kept in the module's cache.";

describe("cache map text", () => {
  it("the full map: five sentences, the second opening 'Either way'", () => {
    expect(cacheMapSentences()).toEqual([
      "An HTML page request is answered from a stored page when the HTML cache has one it may use for this request, and by the origin when it does not.",
      "Either way the module rewrites the page, and the web server compresses and sends it.",
      S3,
      S4,
      "Stored pages and optimized files are kept in the optimizer's cache. Rewrite results and rewritten files are kept in the module's cache.",
    ]);
    expect(cacheMapSentences({ htmlCache: true, optimizer: true, inPlace: true })).toEqual(cacheMapSentences());
  });

  it("HTML cache off, optimizer in use", () => {
    expect(cacheMapSentences(HTML_OFF)).toEqual([
      HTML_OFF_1,
      HTML_OFF_2,
      S3,
      S4,
      "Optimized files are kept in the optimizer's cache. Rewrite results and rewritten files are kept in the module's cache.",
    ]);
    expect(cacheMapLanes(HTML_OFF)).toEqual({
      htmlCache: false,
      inPlace: true,
      inPlaceNote: null,
      optimizerCache: true,
      optimizerCacheText: "The optimizer's cache: optimized files",
    });
  });

  it("no optimizer configured, in-place optimization on", () => {
    expect(cacheMapSentences(NO_OPT_IN_PLACE)).toEqual([
      HTML_OFF_1,
      HTML_OFF_2,
      S3,
      "No optimizer is configured, so in-place optimization runs in the module and keeps its files in the module's cache.",
      MODULE_ONLY_5,
    ]);
    expect(cacheMapLanes(NO_OPT_IN_PLACE)).toMatchObject({
      inPlace: false,
      inPlaceNote: "runs in the module on this server, without the optimizer's cache",
      optimizerCache: false,
    });
  });

  it("no optimizer configured, in-place optimization off", () => {
    expect(cacheMapSentences(NO_OPT_OFF)).toEqual([
      HTML_OFF_1,
      HTML_OFF_2,
      S3,
      "No optimizer is configured, and in-place optimization is off.",
      MODULE_ONLY_5,
    ]);
    expect(cacheMapLanes(NO_OPT_OFF)).toMatchObject({
      htmlCache: false,
      inPlace: false,
      inPlaceNote: "not in use on this server",
      optimizerCache: false,
    });
  });
});

describe("CacheMap", () => {
  const states: Array<[string, CacheMapInUse | undefined]> = [
    ["full", undefined],
    ["HTML cache off", HTML_OFF],
    ["no optimizer, in-place on", NO_OPT_IN_PLACE],
    ["no optimizer, in-place off", NO_OPT_OFF],
  ];

  for (const [name, inUse] of states) {
    it(`prints no figure (${name})`, () => {
      const { body } = render(CacheMap, { props: { inUse, figuresNote: true, initialWidth: 1000 } });
      expect(body).toContain("<svg");
      const text = body.replace(/<[^>]*>/g, " ");
      expect(text).not.toMatch(/\d/);
      for (const sentence of cacheMapSentences(inUse)) expect(text).toContain(sentence);
    });
  }

  it("mutes only the parts a server does not use", () => {
    const at = (inUse?: CacheMapInUse) => render(CacheMap, { props: { inUse, initialWidth: 1000 } }).body;
    const muted = (body: string, part: string) => /\bmuted\b/.test(new RegExp(`<[^>]*data-part="${part}"[^>]*>`).exec(body)?.[0] ?? "");
    const full = at();
    expect(["html-decision", "in-place", "optimizer-cache"].some((p) => muted(full, p))).toBe(false);
    const off = at(HTML_OFF);
    expect([muted(off, "html-decision"), muted(off, "in-place"), muted(off, "optimizer-cache")]).toEqual([true, false, false]);
    expect(off).toContain("The optimizer's cache: optimized files");
    const noOpt = at(NO_OPT_IN_PLACE);
    expect([muted(noOpt, "html-decision"), muted(noOpt, "in-place"), muted(noOpt, "optimizer-cache")]).toEqual([true, true, true]);
    expect(noOpt).toContain("without the optimizer's cache");
  });

  it("names its title and caption, and the Summary's pointer to the table only when asked", () => {
    const plain = render(CacheMap, { props: {} }).body;
    expect(plain).toContain("How the cache answers a request");
    expect(plain).toContain("Not to scale.");
    expect(plain).not.toContain("Figures are in the table above.");
    expect(render(CacheMap, { props: { figuresNote: true } }).body).toContain("Figures are in the table above.");
  });
});

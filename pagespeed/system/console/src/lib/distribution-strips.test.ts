// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.

// A strip's first and last tick under it on a phone: an axis with one
// gridline has the same tick at both ends, and still renders.

import { mkdirSync, readFileSync, writeFileSync } from "node:fs";
import { fileURLToPath } from "node:url";
import { compile, parse } from "svelte/compiler";
import { render } from "svelte/server";
import type { Component } from "svelte";
import { beforeAll, describe, expect, it } from "vitest";

let DistributionStrips: Component<Record<string, unknown>>;

beforeAll(async () => {
  // Compiled for the server, in dev mode so keyed blocks are checked: the unit tests run without the Svelte plugin.
  // Written outside node_modules so its $lib imports are resolved like the sources' own.
  const source = readFileSync(fileURLToPath(new URL("./DistributionStrips.svelte", import.meta.url)), "utf8");
  const { js } = compile(source, { generate: "server", dev: true, filename: "DistributionStrips.svelte" });
  const dir = fileURLToPath(new URL("../../test-results/unit-compiled/", import.meta.url));
  mkdirSync(dir, { recursive: true });
  const file = `${dir}DistributionStrips.js`;
  writeFileSync(file, js.code);
  DistributionStrips = (await import(/* @vite-ignore */ file)).default;
});

const strip = { key: "a", label: "A", histogram: { buckets: [{ start: 500, limit: 510, count: 40 }], min: 500, max: 509 }, unit: "us" };

describe("DistributionStrips", () => {
  it("renders an axis with a single gridline: its first and last tick are the same", () => {
    const axis = { minUs: 100, maxUs: 10_000, binsPerDecade: 10, gridUs: [1_000] };
    const { body } = render(DistributionStrips, { props: { strips: [strip], axis, describedby: "t", testid: "s" } });
    expect(body).toContain('data-chart="strip"');
    expect(body.match(/data-grid="1000"/g)).toHaveLength(1);
  });

  it("keys the first and last tick by position, never by their time, which repeats with one gridline", () => {
    // The browser refuses a keyed list with a repeated key (each_key_duplicate); the server render does not check.
    const ast = parse(readFileSync(fileURLToPath(new URL("./DistributionStrips.svelte", import.meta.url)), "utf8"), { modern: true });
    const blocks: { list: string; key: string | null; index: string | null }[] = [];
    const walk = (node: unknown): void => {
      if (node === null || typeof node !== "object") return;
      const n = node as Record<string, unknown>;
      if (n.type === "EachBlock") {
        const expr = n.expression as { name?: string };
        const key = n.key as { name?: string } | undefined;
        blocks.push({ list: expr.name ?? "", key: key?.name ?? null, index: (n.index as string | undefined) ?? null });
      }
      for (const v of Object.values(n)) if (v !== null && typeof v === "object" && v !== n.parent) walk(v);
    };
    walk(ast.fragment);
    const ends = blocks.filter((b) => b.list === "ends");
    expect(ends).toHaveLength(1);
    expect(ends[0].index).not.toBeNull();
    expect(ends[0].key).toBe(ends[0].index);
  });
});

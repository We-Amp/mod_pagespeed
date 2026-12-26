// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.

// A tile links to the page with its detail only when it is given one: a tile
// whose figure has no other page is plain text, with no empty link.

import { mkdirSync, readFileSync, writeFileSync } from "node:fs";
import { fileURLToPath } from "node:url";
import { compile } from "svelte/compiler";
import { render } from "svelte/server";
import type { Component } from "svelte";
import { beforeAll, describe, expect, it } from "vitest";

let StatTile: Component<Record<string, unknown>>;

beforeAll(async () => {
  // Compiled for the server here: the unit tests run without the Svelte plugin.
  const source = readFileSync(fileURLToPath(new URL("./StatTile.svelte", import.meta.url)), "utf8");
  const { js } = compile(source, { generate: "server", filename: "StatTile.svelte" });
  const dir = fileURLToPath(new URL("../../node_modules/.cache/console-unit/", import.meta.url));
  mkdirSync(dir, { recursive: true });
  const file = `${dir}StatTile.js`;
  writeFileSync(file, js.code);
  StatTile = (await import(/* @vite-ignore */ file)).default;
});

describe("StatTile", () => {
  it("links to its detail when given a page", () => {
    const { body } = render(StatTile, {
      props: { testid: "tile-a", label: "Health", value: "Healthy, ready", href: "#/optimizer", link: "Optimizer status" },
    });
    expect(body).toContain('<a class="stat-tile-link" href="#/optimizer"');
    // Its name carries the tile's, so links to the same page are told apart.
    expect(body).toMatch(/Optimizer status(?:<!--[^>]*-->)*<span class="visually-hidden"> \(Health\)<\/span>(?:<!--[^>]*-->)*<\/a>/);
  });

  it("is a plain tile, with no link, when given none", () => {
    const { body } = render(StatTile, { props: { testid: "tile-b", label: "Health", value: "Healthy, ready" } });
    expect(body).toContain("Healthy, ready");
    expect(body).toContain('data-testid="tile-b"');
    expect(body).not.toContain("<a");
    expect(body).not.toContain("stat-tile-link");
  });
});

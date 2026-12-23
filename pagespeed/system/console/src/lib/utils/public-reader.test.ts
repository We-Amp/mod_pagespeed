// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.

import { describe, expect, it } from "vitest";
import { ApiError } from "$lib/api/client";
import { hasHiddenQuery, isHiddenFromPublic, queryValuesHidden } from "./public-reader";
import { buildUrlRows, DEFAULT_URL_SORT, readWholeIndex } from "./urls-api";

describe("public reader", () => {
  it("knows the module's refusal from any other", () => {
    expect(isHiddenFromPublic(new ApiError(403, "hidden_from_public_reader"))).toBe(true);
    expect(isHiddenFromPublic(new ApiError(403, "whole_server_console_only"))).toBe(false);
    expect(isHiddenFromPublic(null)).toBe(false);
  });

  it("reads the flag of an answer only when it is true", () => {
    expect(queryValuesHidden({ query_values_hidden: true })).toBe(true);
    for (const other of [null, undefined, [], {}, { query_values_hidden: "true" }]) expect(queryValuesHidden(other)).toBe(false);
  });

  it("finds a hidden query value", () => {
    for (const url of ["/p?id=***", "/p?a=1&id=***", "/p?***", "/p?id=***;x=***"]) expect(hasHiddenQuery(url)).toBe(true);
    for (const url of ["/p", "/p***", "/p?id=1", "/p?id=***4", undefined]) expect(hasHiddenQuery(url)).toBe(false);
  });

  const masked = { url: "/p?id=***", hostname: "a.test", scheme: "https", query_masked: true };

  it("a row with a hidden query opens nothing and claims no hold", () => {
    const rows = buildUrlRows(
      { urls: [masked, { url: "/q", hostname: "a.test", scheme: "https" }], query_values_hidden: true },
      [{ url: "/p?id=***", hostname: "a.test", scheme: "https", reason: "processing" }],
      "",
      DEFAULT_URL_SORT,
      null,
    );
    expect(rows.map((r) => [r.display, r.key === null, r.queryHidden, r.cooldown])).toEqual([
      ["https://a.test/p?id=***", true, true, null],
      ["https://a.test/q", false, false, null],
    ]);
  });

  it("rows that look the same with hidden queries are different entries, on every page", async () => {
    const index = await readWholeIndex(
      (offset) => Promise.resolve({ urls: [masked, masked], has_more: offset === 0, next_offset: offset + 2, query_values_hidden: true }),
      100,
      2,
    );
    expect(index.urls).toHaveLength(4);
    expect(index.complete).toBe(true);
    expect(queryValuesHidden(index)).toBe(true);
  });
});

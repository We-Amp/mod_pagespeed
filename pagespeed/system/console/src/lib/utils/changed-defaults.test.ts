// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.

import { describe, expect, it } from "vitest";
import { changedDefaults } from "./changed-defaults";

describe("changedDefaults", () => {
  it("is null when the module does not send the list, and empty when nothing changed", () => {
    expect(changedDefaults(undefined)).toBeNull();
    expect(changedDefaults("x")).toBeNull();
    expect(changedDefaults([])).toEqual([]);
  });
  it("explains three settings and leaves out rows it cannot read", () => {
    const rows = changedDefaults([
      { name: "HonorCsp", value: "off", default: "on" },
      { name: "BlockPurges", value: "all", default: "none" },
      { name: "IgnoreClientDirectives", value: "all", default: "reload-files" },
      { name: "ImplicitCacheTtlMs", value: "1000", default: "300000" },
      { name: "DaemonHtmlCachePolicy", value: "path=/a/* off", default: "" },
      null,
      { value: "x" },
    ])!;
    expect(rows.map((r) => [r.name, r.value, r.default, r.note !== null])).toEqual([
      ["HonorCsp", "off", "on", true],
      ["BlockPurges", "all", "none", true],
      ["IgnoreClientDirectives", "all", "reload-files", true],
      ["ImplicitCacheTtlMs", "1000", "300000", false],
      ["DaemonHtmlCachePolicy", "path=/a/* off", "not set", false],
    ]);
  });
});

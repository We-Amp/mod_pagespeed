// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.

import { describe, expect, it } from "vitest";
import { hideIntro, introFacts, introHidden, introLinks } from "./public-intro";

const memory = (): Storage => {
  const m = new Map<string, string>();
  return {
    getItem: (k) => m.get(k) ?? null,
    setItem: (k, v) => void m.set(k, v),
    removeItem: (k) => void m.delete(k),
    clear: () => m.clear(),
    key: () => null,
    get length() {
      return m.size;
    },
  };
};

describe("the public intro", () => {
  it("reads purge and statistics logging from the configuration text", () => {
    expect(introFacts("Options\n  StatisticsLogging (asle)   True\n")).toEqual({ statisticsLogging: true });
    expect(introFacts("Options\n  StatisticsLogging (asle)   False\n")).toEqual({ statisticsLogging: false });
    expect(introFacts(null)).toEqual({ statisticsLogging: false });
  });
  it("offers only the pages that have something to show", () => {
    expect(introLinks({ statisticsLogging: false }, false).map((l) => l.label)).toEqual(["Savings"]);
    expect(introLinks({ statisticsLogging: true }, true).map((l) => l.label)).toEqual(["Savings", "Graphs", "Optimizer status"]);
  });
  it("remembers a hidden card per console, and survives a storage that throws", () => {
    const s = memory();
    expect(introHidden("/pagespeed_global_admin", s)).toBe(false);
    hideIntro("/pagespeed_global_admin", s);
    expect(introHidden("/pagespeed_global_admin", s)).toBe(true);
    expect(introHidden("/pagespeed_admin", s)).toBe(false);
    const broken = { getItem: () => { throw new Error("denied"); }, setItem: () => { throw new Error("denied"); } } as unknown as Storage;
    expect(introHidden("/x", broken)).toBe(false);
    expect(() => hideIntro("/x", broken)).not.toThrow();
  });
});

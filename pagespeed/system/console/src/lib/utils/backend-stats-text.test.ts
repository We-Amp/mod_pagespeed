// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.

import { describe, expect, it } from "vitest";
import { backendStatValue, isBackendStatNote } from "./backend-stats-text";

describe("backend statistics values", () => {
  it("writes whole numbers with separators, as everywhere else", () => {
    expect(backendStatValue("Total put operations", "18938")).toBe("18,938");
    expect(backendStatValue("hits", "871951 (92.80%)")).toBe("871,951 (92.80%)");
    expect(backendStatValue("Current size bytes", "79.2 MB")).toBe("79.2 MB");
    expect(backendStatValue("Entries used", "")).toBe("");
  });
  it("leaves numbers that are not counts as written", () => {
    expect(backendStatValue("Shared memory segment id", "123456")).toBe("123456");
    expect(backendStatValue("RAM cache bytes", "1048576")).toBe("1048576");
    expect(backendStatValue("Format version", "20251")).toBe("20251");
  });
  it("the Scope line is a note", () => {
    expect(isBackendStatNote("Scope")).toBe(true);
    expect(isBackendStatNote("Evictions")).toBe(false);
  });
});

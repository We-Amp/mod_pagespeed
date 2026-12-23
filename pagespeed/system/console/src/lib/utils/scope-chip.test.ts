// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.

import { describe, expect, it } from "vitest";
import { SCOPE_CHIP_LINK_SUFFIX, SCOPE_CHIP_LINK_TITLE, moduleCountsWholeServer, scopeChipHref, scopeChipShown, scopeExplanation } from "./scope-chip";

describe("moduleCountsWholeServer", () => {
  it("is the whole server's on its own console, and on a host's console of a server without per-host statistics", () => {
    expect(moduleCountsWholeServer(true, undefined)).toBe(true);
    expect(moduleCountsWholeServer(false, false)).toBe(true);
    expect(moduleCountsWholeServer(false, true)).toBe(false);
    expect(moduleCountsWholeServer(false, undefined)).toBe(false);
  });
});

describe("scopeChipShown", () => {
  it("shows nothing on the whole-server console without a lens", () => {
    expect(scopeChipShown(true, true, false)).toBe(false);
  });

  it("marks the whole-server cards under a host lens", () => {
    expect(scopeChipShown(true, true, true)).toBe(true);
  });

  it("marks only the whole-server cards on a per-host console", () => {
    expect(scopeChipShown(true, false, false)).toBe(true);
    expect(scopeChipShown(false, false, false)).toBe(false);
  });

  it("never marks a card about the host the console covers", () => {
    expect(scopeChipShown(false, false, true)).toBe(false);
    expect(scopeChipShown(false, true, true)).toBe(false);
  });
});

describe("scopeChipHref", () => {
  const href = "/pagespeed_global_admin/";

  it("leads a per-host console to the whole-server console", () => {
    expect(scopeChipHref(false, href, "unknown")).toBe(href);
    expect(scopeChipHref(false, href, "open")).toBe(href);
  });

  it("is no link where the whole-server console refuses visitors", () => {
    expect(scopeChipHref(false, href, "closed")).toBeNull();
  });

  it("is no link without an address (a renamed admin path)", () => {
    expect(scopeChipHref(false, null, "unknown")).toBeNull();
  });

  it("is no link on the whole-server console itself", () => {
    expect(scopeChipHref(true, href, "open")).toBeNull();
  });
});

describe("the scope chip link's words", () => {
  it("say where it leads, after the chip's text", () => {
    expect(SCOPE_CHIP_LINK_SUFFIX).toBe(" — open the whole-server console");
    expect(SCOPE_CHIP_LINK_TITLE).toBe("Open the whole-server console");
  });
});

describe("scopeExplanation", () => {
  it("says what each scope's figures cover, as a sentence", () => {
    expect(scopeExplanation(true)).toBe("The figures cover every site this web server serves.");
    expect(scopeExplanation(false)).toMatch(/^The figures are this host's; .+\.$/);
  });
});

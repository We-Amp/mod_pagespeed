// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.

import { afterEach, describe, expect, it, vi } from "vitest";
import { detectBasePath } from "./base-path";

function at(pathname: string) {
  vi.stubGlobal("window", { location: { pathname } });
  return detectBasePath();
}

afterEach(() => {
  vi.unstubAllGlobals();
});

describe("detectBasePath", () => {
  it("takes the base from the serving path, without the trailing slash or console segment", () => {
    expect(at("/pagespeed_admin/")).toEqual({ basePath: "/pagespeed_admin", isGlobal: false });
    expect(at("/pagespeed_global_admin/console")).toEqual({ basePath: "/pagespeed_global_admin", isGlobal: true });
    expect(at("/secret-admin/")).toEqual({ basePath: "/secret-admin", isGlobal: false });
    expect(at("/")).toEqual({ basePath: "", isGlobal: false });
  });

  it("never makes the base a reference to another host", () => {
    for (const path of ["//evil.example/pagespeed_admin/", "/\\evil.example/pagespeed_admin/", "///\\evil.example/pagespeed_admin/"]) {
      const { basePath } = at(path);
      expect(basePath).toBe("/evil.example/pagespeed_admin");
      expect(basePath.startsWith("//")).toBe(false);
    }
  });

  it("collapses leading slashes to one, so a doubled slash keeps the console working", () => {
    expect(at("//pagespeed_admin/")).toEqual({ basePath: "/pagespeed_admin", isGlobal: false });
    expect(at("//pagespeed_global_admin/")).toEqual({ basePath: "/pagespeed_global_admin", isGlobal: true });
    expect(at("///secret-admin/console")).toEqual({ basePath: "/secret-admin", isGlobal: false });
  });
});

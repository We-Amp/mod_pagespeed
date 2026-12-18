// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.

import { beforeEach, describe, expect, it, vi } from "vitest";
import { ApiError } from "$lib/api/client";
import type { CacheEntryKey } from "$lib/api/types";
import {
  forgetSites,
  knownSite,
  markResolved,
  resolveSite,
  stashUrlBack,
  takeUrlBack,
  wasResolved,
  withSite,
} from "./site-resolve";

const SITE = "a".repeat(64);
const OTHER = "b".repeat(64);
const KEY: CacheEntryKey = { url: "/hero.png", host: "www.example.test", scheme: "https" };
const row = (over: Record<string, unknown>) => ({ url: "/x.css", hostname: "www.example.test", scheme: "https", site: SITE, ...over });

beforeEach(() => forgetSites());

describe("resolveSite", () => {
  it("names the site of the host's row, and asks for that host once per session", async () => {
    const read = vi.fn().mockResolvedValue({ urls: [row({})] });
    expect(await resolveSite(KEY, read)).toEqual({ kind: "site", site: SITE });
    expect(await resolveSite({ ...KEY, url: "/other.png" }, read)).toEqual({ kind: "site", site: SITE });
    expect(read).toHaveBeenCalledTimes(1);
    expect(read).toHaveBeenCalledWith("www.example.test");
    expect(knownSite("www.example.test")).toBe(SITE);
  });

  it("prefers the row of the URL itself when a host's rows carry two sites", async () => {
    const read = vi.fn().mockResolvedValue({ urls: [row({ site: OTHER }), row({ url: "/hero.png" })] });
    expect(await resolveSite(KEY, read)).toEqual({ kind: "site", site: SITE });
  });

  it("no row of the host is none; rows without a site are an unpartitioned cache; the host is asked again later", async () => {
    const read = vi.fn().mockResolvedValue({ urls: [row({ hostname: "cdn.example.test" })] });
    expect(await resolveSite(KEY, read)).toEqual({ kind: "none" });
    read.mockResolvedValue({ urls: [row({ site: undefined })] });
    expect(await resolveSite(KEY, read)).toEqual({ kind: "unpartitioned" });
    read.mockResolvedValue({});
    expect(await resolveSite(KEY, read)).toEqual({ kind: "none" });
    expect(read).toHaveBeenCalledTimes(3);
  });

  it("a busy index is 'try again', never 'no record'; any other failure is a failure", async () => {
    expect(await resolveSite(KEY, () => Promise.reject(new ApiError(429, "Too Many Requests")))).toEqual({ kind: "busy" });
    expect(await resolveSite(KEY, () => Promise.reject(new ApiError(403, "Forbidden")))).toEqual({ kind: "failed" });
    expect(await resolveSite(KEY, () => Promise.reject(new Error("cannot reach the server")))).toEqual({ kind: "failed" });
  });
});

describe("withSite", () => {
  it("adds the site only when one was found", () => {
    expect(withSite(KEY, { kind: "site", site: SITE })).toEqual({ ...KEY, site: SITE });
    expect(withSite(KEY, { kind: "none" })).toBe(KEY);
    expect(withSite(KEY, { kind: "busy" })).toBe(KEY);
  });
});

describe("addresses the console completed", () => {
  it("remembers which sited addresses came from the host, not from the URL's own row", () => {
    expect(wasResolved("#/urls/detail?url=%2Fhero.png")).toBe(false);
    markResolved("#/urls/detail?url=%2Fhero.png");
    expect(wasResolved("#/urls/detail?url=%2Fhero.png")).toBe(true);
  });
});

describe("the way back across the address rewrite", () => {
  it("is read once, then gone", () => {
    const store = new Map<string, string>();
    vi.stubGlobal("sessionStorage", {
      getItem: (k: string) => store.get(k) ?? null,
      setItem: (k: string, v: string) => void store.set(k, v),
      removeItem: (k: string) => void store.delete(k),
    });
    expect(takeUrlBack()).toBeNull();
    stashUrlBack("#/logs?q=hero");
    expect(takeUrlBack()).toBe("#/logs?q=hero");
    expect(takeUrlBack()).toBeNull();
    vi.unstubAllGlobals();
  });

  it("a browser that refuses storage loses only the way back", () => {
    vi.stubGlobal("sessionStorage", {
      getItem: () => {
        throw new Error("denied");
      },
      setItem: () => {
        throw new Error("denied");
      },
      removeItem: () => {},
    });
    expect(() => stashUrlBack("#/logs")).not.toThrow();
    expect(takeUrlBack()).toBeNull();
    vi.unstubAllGlobals();
  });
});

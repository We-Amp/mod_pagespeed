// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.

import { describe, it, expect, vi } from "vitest";
import { configAnswered, displayHost, knownPerVhostScope, publicByConfiguration, resolveScope, SCOPE_WAIT_MS, scopeLine, scopeSettled, statisticsScopeLine } from "./config-scope";

describe("scopeLine", () => {
  it("names the vhost for a per-vhost console", () => {
    expect(scopeLine({ scope: "vhost", host: "site-b.test:81" })).toBe(
      "Configuration of this host (site-b.test:81)");
  });
  it("names the whole server on the whole-server console", () => {
    expect(scopeLine({ scope: "global", host: "" })).toBe(
      "Whole-server configuration");
  });
  it("falls back when the backend predates the scope field", () => {
    expect(scopeLine({})).toBe("Configuration");
  });
});

describe("statisticsScopeLine", () => {
  it("names the whole server on the whole-server console", () => {
    expect(statisticsScopeLine(true)).toBe(
      "Whole-server statistics");
  });
  it("names the vhost for a per-vhost console", () => {
    expect(statisticsScopeLine(false)).toBe("Statistics of this host");
  });
});

describe("displayHost", () => {
  it("keeps a named host and its port", () => {
    expect(displayHost("www.example.test:80", "console.test")).toBe("www.example.test:80");
    expect(displayHost("[::1]:8080", "console.test")).toBe("[::1]:8080");
  });
  it("drops a zero port", () => {
    expect(displayHost("www.example.test:0", "console.test")).toBe("www.example.test");
    // A public console masks an internal host name: the host the browser used names it instead.
    expect(displayHost("[internal address]", "console.test")).toBe("console.test");
    expect(displayHost("[internal address]:8080", "console.test")).toBe("console.test");
  });
  it("falls back to the host the browser used when the name is empty", () => {
    expect(displayHost(":0", "console.test:8080")).toBe("console.test:8080");
    expect(displayHost("", "console.test")).toBe("console.test");
    expect(displayHost(undefined, "console.test")).toBe("console.test");
  });
  it("treats a non-string host (the daemon is untrusted) as absent", () => {
    expect(displayHost(42 as unknown as string, "console.test")).toBe("console.test");
    expect(displayHost({ toString: () => "evil" } as unknown as string, "console.test")).toBe("console.test");
  });
});

describe("resolveScope", () => {
  it("the configuration's own scope wins over the admin path", () => {
    expect(resolveScope(false, { scope: "global", host: "" }, "console.test")).toEqual({ isGlobal: true, host: "" });
    expect(resolveScope(true, { scope: "vhost", host: ":0" }, "console.test")).toEqual({
      isGlobal: false,
      host: "console.test",
    });
  });
  it("without a configuration answer the admin path decides", () => {
    expect(resolveScope(true, null, "console.test")).toEqual({ isGlobal: true, host: "" });
    expect(resolveScope(false, null, "console.test")).toEqual({ isGlobal: false, host: "console.test" });
  });
});

describe("knownPerVhostScope", () => {
  it("is not known before /config answers, even when the path guesses per-vhost", () => {
    expect(knownPerVhostScope(null, false)).toBe(false);
  });
  it("is known once /config has settled on a per-vhost scope", () => {
    expect(knownPerVhostScope({ scope: "vhost", host: "www.example.test:80" }, false)).toBe(true);
  });
  it("is not known on the global console, even though /config has answered", () => {
    expect(knownPerVhostScope({ scope: "global", host: "" }, true)).toBe(false);
  });
});

describe("statisticsScopeLine with a host", () => {
  it("names the host of a per-vhost console", () => {
    expect(statisticsScopeLine(false, "www.example.test")).toBe("Statistics of this host (www.example.test)");
    expect(statisticsScopeLine(false, "www.example.test", true)).toBe("Statistics of this host (www.example.test)");
  });
  it("says the figures are the whole server's exactly when per-host statistics are off", () => {
    expect(statisticsScopeLine(false, "www.example.test", false)).toBe(
      "Statistics of this host (www.example.test). Per-host statistics are off, so these figures cover the whole server.");
    expect(statisticsScopeLine(true, "", false)).toBe("Whole-server statistics");
  });
  it("ignores the host on the global console", () => {
    expect(statisticsScopeLine(true, "www.example.test")).toBe(
      "Whole-server statistics");
  });
});

describe("publicByConfiguration", () => {
  it("reads PublicAdminAccess from the configuration text", () => {
    expect(publicByConfiguration("Version: 18: on\n\nOptions\n  PublicAdminAccess (paa)                True\n")).toBe(true);
    expect(publicByConfiguration("Options\n  PublicAdminAccess (paa)   on")).toBe(true);
    expect(publicByConfiguration("Options\n  PublicAdminAccess (paa)   False")).toBe(false);
    expect(publicByConfiguration("Options\n  StatisticsLogging (sl)   True")).toBe(false);
    expect(publicByConfiguration(undefined)).toBe(false);
  });
});

describe("scopeSettled", () => {
  const settled = async (p: Promise<void>) => {
    let done = false;
    void p.then(() => (done = true));
    await Promise.resolve();
    await Promise.resolve();
    return done;
  };

  it("lets a read go at once when the scope is known or the path says whole server", async () => {
    const never = new Promise<void>(() => {});
    expect(await settled(scopeSettled({ config: { scope: "vhost", host: "a.test" } as never, isGlobal: false, configRead: never }))).toBe(true);
    expect(await settled(scopeSettled({ config: null, isGlobal: true, configRead: never }))).toBe(true);
  });

  it("on a per-host path waits for the configuration, never longer than the cap", async () => {
    vi.useFakeTimers();
    try {
      let answer = () => {};
      const configRead = new Promise<void>((r) => (answer = r));
      const waiting = scopeSettled({ config: null, isGlobal: false, configRead });
      expect(await settled(waiting)).toBe(false);
      answer();
      expect(await settled(waiting)).toBe(true);
      const stuck = scopeSettled({ config: null, isGlobal: false, configRead: new Promise<void>(() => {}) });
      vi.advanceTimersByTime(SCOPE_WAIT_MS - 1);
      expect(await settled(stuck)).toBe(false);
      vi.advanceTimersByTime(1);
      expect(await settled(stuck)).toBe(true);
    } finally {
      vi.useRealTimers();
    }
  });

  it("configAnswered waits for the configuration even on the whole-server path, and as long as scopeSettled at most", async () => {
    vi.useFakeTimers();
    try {
      let answer = () => {};
      const configRead = new Promise<void>((r) => (answer = r));
      const waiting = configAnswered({ configRead });
      expect(await settled(waiting)).toBe(false);
      answer();
      expect(await settled(waiting)).toBe(true);
      const stuck = configAnswered({ configRead: new Promise<void>(() => {}) });
      vi.advanceTimersByTime(SCOPE_WAIT_MS - 1);
      expect(await settled(stuck)).toBe(false);
      vi.advanceTimersByTime(1);
      expect(await settled(stuck)).toBe(true);
    } finally {
      vi.useRealTimers();
    }
  });
});

// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.

import { afterEach, describe, expect, it, vi } from "vitest";
import { AdminApiClient, ApiError } from "$lib/api/client";
import {
  PURGE_BLOCK_TEXT,
  flushFileText,
  purgeBadge,
  purgeCommand,
  purgeOffer,
  purgeOffered,
  purgeRefusal,
} from "./purge-block";

const ON = { purge_enabled: true };

describe("purgeOffer", () => {
  it("offers everything when nothing blocks, also on a module without the fields", () => {
    expect(purgeOffer(ON, false)).toEqual({ one: null, all: null });
    expect(purgeOffered(ON, false)).toBe(true);
    expect(purgeOffered({ purge_enabled: false }, false)).toBe(false);
    expect(purgeOffered({}, false)).toBe(false);
  });
  it("tells a blocked URL purge from a blocked purge of the entire cache", () => {
    expect(purgeOffer({ ...ON, purge_blocked: "console", purge_all_blocked: "whole" }, false)).toEqual({ one: "setting", all: "setting" });
    expect(purgeOffer({ ...ON, purge_all_blocked: "whole" }, false)).toEqual({ one: null, all: "setting" });
  });
  it("offers nobody a purge on a public console, and lets BlockPurges win there", () => {
    expect(purgeOffer(ON, true)).toEqual({ one: "public", all: "public" });
    expect(purgeOffer({ ...ON, purge_blocked: "public_console", purge_all_blocked: "public_console" }, true)).toEqual({ one: "public", all: "public" });
    expect(purgeOffer({ ...ON, purge_blocked: "public_console", purge_all_blocked: "whole" }, true)).toEqual({ one: "public", all: "setting" });
    expect(purgeOffer({ ...ON, purge_blocked: "console" }, true)).toEqual({ one: "setting", all: "setting" });
    // The refusal says it too, when the configuration could not be read.
    expect(purgeOffer({ ...ON, purge_blocked: "public_console" }, false).one).toBe("public");
    expect(purgeOffered(ON, true)).toBe(false);
  });
});

describe("purgeBadge", () => {
  it("names each state", () => {
    expect(purgeBadge({ purge_enabled: false })).toEqual({ text: "Purging off", ok: false });
    expect(purgeBadge(ON)).toEqual({ text: "Purging on", ok: true });
    expect(purgeBadge({ ...ON, purge_all_blocked: "whole" }).text).toBe("Purging on");
    expect(purgeBadge({ ...ON, purge_blocked: "console" }).text).toBe("Purges blocked");
    expect(purgeBadge({ ...ON, purge_blocked: "public_console" }).text).toBe("Purging on the server only");
  });
});

describe("flushFileText", () => {
  it("names cache.flush, says why it is off, or says nothing", () => {
    expect(flushFileText({ ...ON, flush_file: true }, null)).toBe(PURGE_BLOCK_TEXT.flushOn);
    expect(flushFileText({ ...ON, flush_file: false }, null)).toBe(PURGE_BLOCK_TEXT.flushOff);
    expect(flushFileText(ON, null)).toBeNull();
    expect(flushFileText({ purge_enabled: false, flush_file: false }, null)).toBeNull();
  });
  it("names the configured file where purging is off, and never while it is on", () => {
    const config = "Options\n  CacheFlushFilename (acff)            my.flush\n";
    expect(flushFileText({ purge_enabled: false, flush_file: true }, config)).toBe(PURGE_BLOCK_TEXT.flushNamed);
    expect(flushFileText({ purge_enabled: false, flush_file: true }, "")).toBe(PURGE_BLOCK_TEXT.flushOn);
    expect(flushFileText({ ...ON, flush_file: true }, config)).toBe(PURGE_BLOCK_TEXT.flushOn);
  });
});

describe("purgeCommand", () => {
  const AT = { protocol: "https:", host: "www.example.com", basePath: "/pagespeed_admin", iis: false };
  it("asks this console's address over the loopback interface", () => {
    expect(purgeCommand(AT, "url")).toBe(
      'curl -G -X POST -H "Content-Length: 0" -H "X-Requested-With: XMLHttpRequest" --connect-to "::127.0.0.1:" ' +
        '--data-urlencode "purge=https://www.example.com/page" "https://www.example.com/pagespeed_admin/cache"',
    );
    expect(purgeCommand(AT, "all")).toContain('--data-urlencode "purge=*" ');
    expect(purgeCommand({ ...AT, iis: true }, "all")).toMatch(/^curl\.exe -G /);
    expect(purgeCommand({ ...AT, host: "[::1]:8080" }, "url")).toMatch(/^curl -g -G .*"https:\/\/\[::1\]:8080\/pagespeed_admin\/cache"$/);
  });
  it("lets nothing through that a shell reads inside double quotes", () => {
    const text = purgeCommand({ ...AT, host: "$(id).example.com", basePath: "/a$(id)`id`!x'\"\\/admin" }, "url");
    expect(text).not.toMatch(/[$`!\\'()]/);
    expect(text.split('"').length % 2).toBe(1);
  });
});

describe("purgeRefusal", () => {
  afterEach(() => vi.unstubAllGlobals());

  it("reads the server's 403 into a sentence", async () => {
    const sentence = async (kind: string) => {
      vi.stubGlobal("fetch", async () =>
        new Response(JSON.stringify({ success: false, error: "purge_blocked", kind, setting: "BlockPurges" }), { status: 403 }),
      );
      return purgeRefusal(await new AdminApiClient("").purgeUrl("https://a.example/x").catch((e: unknown) => e));
    };
    expect(await sentence("console")).toBe("Not purged: purges are blocked by BlockPurges.");
    expect(await sentence("whole")).toBe("Not purged: purging the entire cache is blocked by BlockPurges.");
    expect(await sentence("public_console")).toBe("Not purged: a public console purges only for requests made on the server itself.");
  });
  it("leaves every other failure alone", () => {
    expect(purgeRefusal(new ApiError(403, "URL belongs to another host; use that host's console"))).toBeNull();
    expect(purgeRefusal(new Error("purge_blocked"))).toBeNull();
  });
});

// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.

import { readFileSync } from "node:fs";
import { describe, expect, it } from "vitest";
import { ApiError } from "$lib/api/client";
import { NetworkError } from "$lib/api/connection";
import type { DaemonHealthResponse } from "$lib/api/types";
import {
  cacheOf,
  collectDiagnostics,
  configHash,
  copyText,
  diagnosticsFileName,
  diagnosticsText,
  healthChecks,
  KEY_COUNTERS,
  cutPolicyText,
  lastWarnings,
  maskClientAddresses,
  POLICY_TEXT_REMOVED,
  optimizerLine,
  redactConfig,
  scrubSecrets,
  stripUrlParameters,
  stripQueryStrings,
  type DiagnosticsApi,
  type DiagnosticsData,
} from "./diagnostics";

const AT = Date.UTC(2026, 9, 2, 10, 25, 51);
const EMPTY_SHA = "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855";
const msg = (severity: string, message: string) => ({ severity, message });
const WHOLE = "whole server";

/** A bundle's inputs with nothing remarkable in them; tests override what they look at. */
const data = (over: Partial<DiagnosticsData> = {}): DiagnosticsData => ({
  generatedAt: AT,
  build: "v1.16.0-86-g0cdb738df",
  userAgent: "Mozilla/5.0 (X11; Linux x86_64) Test/1.0",
  server: "apache",
  moduleStartMs: AT - 26 * 3600_000,
  optimizerStartMs: AT - 3600_000,
  optimizer: "2.1.0 (affafd3)",
  checks: [
    { name: "cache_open", pass: true },
    { name: "shared_config_version", pass: false },
  ],
  findings: [],
  counters: { page_load_count: 12, cache_hits: 3 },
  cache: { caches: [{ name: "HTTP cache", summary: "Stats(http,Compressed(Fallback(File)))" }], backend: ["Current entries: 74"], purgeEnabled: true },
  purge: { globalMs: null, urls: 2 },
  configSha256: EMPTY_SHA,
  configText: "",
  messages: [],
  ...over,
});

describe("cutPolicyText", () => {
  // The messages that quote DaemonHtmlCachePolicy text, as the module logs them.
  const shapes: Array<[string, string]> = [
    [
      "[Sun, 13 Dec 2026 21:00:00 GMT] [Error] [4242] DaemonHtmlCachePolicy /members-only* of: unknown key of; " +
        "DaemonHtmlCache neither stores nor serves for this configuration and runs report-only",
      "[Sun, 13 Dec 2026 21:00:00 GMT] [Error] [4242] ",
    ],
    [
      "Directive [pagespeed daemonhtmlcachepolicy /secret-launch/* off] cannot be set inside a match block; ignoring.",
      "Directive [pagespeed ",
    ],
    [
      "Error handling config line [DaemonHtmlCachePolicy /account/private-orders/* off extra]: " +
        "[/account/private-orders/* off extra: takes a path pattern and a key list]",
      "Error handling config line [",
    ],
    [
      'DaemonHtmlCachePolicy: server "shop.example" replaces the 2 rules inherited from the http block; ' +
        "these inherited off rules no longer apply: /cart*, /checkout/*",
      "",
    ],
  ];
  it("keeps the text before the option's name and drops the rest, in any letter case", () => {
    for (const [message, kept] of shapes) {
      expect(cutPolicyText(message)).toBe(`${kept}${POLICY_TEXT_REMOVED}`);
    }
    expect(cutPolicyText("[Warning] slow fetch of /cart")).toBe("[Warning] slow fetch of /cart");
  });
  it("leaves no rule pattern in a bundle's warnings", () => {
    const text = diagnosticsText(data({ messages: shapes.map(([m]) => msg("warning", m)) }), WHOLE);
    for (const p of ["/members-only", "/secret-launch", "/account/private-orders", "/cart*", "/checkout"]) {
      expect(text.includes(p), p).toBe(false);
    }
    expect(text.split(POLICY_TEXT_REMOVED).length - 1).toBe(4);
  });
});

describe("lastWarnings", () => {
  it("keeps warnings and worse, the last ones, newest first", () => {
    const list = [msg("warning", "w1"), msg("info", "i1"), msg("error", "e1"), msg("fatal", "f1"), msg("warning", "w2")];
    expect(lastWarnings(list)).toEqual([msg("warning", "w2"), msg("fatal", "f1"), msg("error", "e1"), msg("warning", "w1")]);
    expect(lastWarnings(list, 2)).toEqual([msg("warning", "w2"), msg("fatal", "f1")]);
  });
  it("ignores junk", () => {
    expect(lastWarnings("nope")).toEqual([]);
    expect(lastWarnings([null, 3, { severity: "warning" }, { severity: 1, message: "x" }, msg("warning", "ok")])).toEqual([
      msg("warning", "ok"),
    ]);
  });
  it("keeps at most 50", () => {
    const many = Array.from({ length: 80 }, (_, i) => msg("warning", `w${i}`));
    const out = lastWarnings(many);
    expect(out).toHaveLength(50);
    expect(out[0].message).toBe("w79");
  });
});

describe("diagnosticsText", () => {
  it("is plain text in a fixed order", () => {
    const text = diagnosticsText(
      data({
        messages: [msg("info", "hello"), msg("warning", "[Fri, 02 Oct 2026 10:25:51 GMT] [Warning] [531] slow 1")],
        findings: [{ severity: "warning", label: "Fetch failures", message: "3 fetches failed", fix: "Check the origin." }],
      }),
      WHOLE,
    );
    expect(text).toBe(
      [
        "mod_pagespeed diagnostics",
        "Generated: 2026-10-02T10:25:51.000Z",
        "Console: whole server",
        "Build: v1.16.0-86-g0cdb738df",
        "Web server: Apache (reported by the module)",
        "Browser: Mozilla/5.0 (X11; Linux x86_64) Test/1.0",
        "Module started: 2026-10-01T08:25:51.000Z (running for 1 d 2 h)",
        "Optimizer: 2.1.0 (affafd3)",
        "Optimizer started: 2026-10-02T09:25:51.000Z (running for 1 h)",
        `Configuration SHA-256: ${EMPTY_SHA}`,
        "",
        "Findings (1, from one reading):",
        "- [warning] Fetch failures: 3 fetches failed",
        "  Fix: Check the origin.",
        "",
        "Optimizer checks:",
        "  cache_open: pass",
        "  shared_config_version: FAIL",
        "",
        "Key counters (since the web server started or reloaded):",
        ...KEY_COUNTERS.map((n) => `  ${n}: ${n === "page_load_count" ? "12" : n === "cache_hits" ? "3" : "not reported"}`),
        "",
        "Caches:",
        "  HTTP cache: Stats(http,Compressed(Fallback(File)))",
        "  Current entries: 74",
        "Purging: on; entire cache last purged: never; 2 URLs in the purge set",
        "",
        "The last warning or error:",
        "[warning] [Fri, 02 Oct 2026 10:25:51 GMT] [Warning] [531] slow 1",
        "",
        "Left out of this bundle:",
        "- the configuration text (its SHA-256 is above)",
        "- query strings in addresses",
        "- fragments and path parameters in addresses",
        "- client addresses in log lines",
        "- cookie and authorization header values, tokens, passwords",
        "- the addresses in the purge set",
        "- informational log lines, findings that need two readings",
        "",
      ].join("\n"),
    );
  });

  it("says what it could not read", () => {
    const text = diagnosticsText(
      data({
        server: null,
        userAgent: "",
        moduleStartMs: null,
        optimizerStartMs: null,
        optimizer: "not configured",
        checks: null,
        findings: null,
        counters: null,
        cache: null,
        purge: null,
        configSha256: null,
        configText: null,
      }),
      "this host (www.example.test:80)",
      { queryStrings: false, configText: true },
    );
    expect(text).toContain("Console: this host (www.example.test:80)\n");
    expect(text).toContain("Web server: not reported\n");
    expect(text).toContain("Browser: unknown\n");
    expect(text).toContain("Module started: unknown\n");
    expect(text).toContain("Optimizer started: unknown\n");
    expect(text).toContain("Configuration SHA-256: could not be read\n");
    expect(text).toContain("Findings: could not be read\n");
    expect(text).toContain("Optimizer checks: could not be read\n");
    expect(text).toContain("Key counters: could not be read\n");
    expect(text).toContain("Caches: could not be read\n");
    expect(text).toContain("Purging: unknown; purge set could not be read\n");
    expect(text).toContain("\nWarnings and errors: none in the log\n");
    expect(text).toContain("\nConfiguration: could not be read\n");
  });

  it("says never for a whole-cache time of 1970, and names a flush-file purge in the same line, as the Cache page does", () => {
    const epoch = diagnosticsText(data({ purge: { globalMs: 0, urls: 0 } }), WHOLE);
    expect(epoch).toContain("Purging: on; entire cache last purged: never; 0 URLs in the purge set\n");
    expect(epoch).not.toContain("1970");
    expect(epoch).not.toContain("cache.flush");
    const flushed = diagnosticsText(data({ counters: { cache_flush_timestamp_ms: Date.UTC(2026, 11, 9, 18, 0, 0) } }), WHOLE);
    // One line: no "never" above a flush-file purge.
    expect(flushed).toContain("entire cache last purged: 2026-12-09T18:00:00.000Z (by the flush file); ");
    expect(flushed).not.toContain("purged: never");
    // A later purge from this console is the one named.
    const later = diagnosticsText(
      data({ purge: { globalMs: Date.UTC(2026, 11, 10, 8, 0, 0), urls: 0 }, counters: { cache_flush_timestamp_ms: Date.UTC(2026, 11, 9, 18, 0, 0) } }),
      WHOLE,
    );
    expect(later).toContain("entire cache last purged: 2026-12-10T08:00:00.000Z; 0 URLs");
  });

  it("says none when one reading found nothing", () => {
    const text = diagnosticsText(data({ checks: [], cache: { caches: [], backend: [], purgeEnabled: false } }), WHOLE);
    expect(text).toContain("\nFindings: none in one reading\n");
    expect(text).toContain("\nOptimizer checks: none reported\n");
    expect(text).toContain("\nCaches: none reported\nPurging: off;");
  });

  it("the diagnostics bundle is plain text: one line per message, markup kept as characters", () => {
    const text = diagnosticsText(
      data({ messages: [msg("error", "line one\n[error] forged line\r<script>alert(1)</script>"), msg("warning", "second")] }),
      WHOLE,
    );
    expect(text).toContain("The last 2 warnings and errors, newest first:\n[warning] second\n");
    expect(text).toContain("[error] line one [error] forged line <script>alert(1)</script>\n");
  });

  it("removes query strings by default, everywhere, and keeps them on request", () => {
    const d = data({
      messages: [msg("error", "Fetch of https://www.example.test/a.css?v=1&session=abc failed.")],
      findings: [{ severity: "warning", label: "Slow", message: "/b.js?x=1 is slow", fix: "Look at https://example.com/?q=2#top." }],
      configText: "ModPagespeedMapOriginDomain http://origin.example.test/?k=v",
    });
    const stripped = diagnosticsText(d, WHOLE, { queryStrings: false, configText: true });
    expect(stripped).toContain("Fetch of https://www.example.test/a.css?[query removed] failed.\n");
    expect(stripped).toContain("/b.js?[query removed] is slow");
    expect(stripped).toContain("Look at https://example.com/?[query removed]#[fragment removed].");
    expect(stripped).toContain("ModPagespeedMapOriginDomain http://origin.example.test/?[query removed]");
    expect(stripped).not.toMatch(/session=|v=1|x=1|q=2|k=v/);
    expect(stripped).toContain("- query strings in addresses\n");
    const kept = diagnosticsText(d, WHOLE, { queryStrings: true, configText: true });
    expect(kept).toContain("a.css?v=1&session=[redacted] failed.");
    expect(kept).not.toContain("- query strings in addresses");
  });

  it("leaves the configuration text out unless asked, and then replaces secret-looking values", () => {
    const marker = "pagespeed-config-marker-7f3a";
    const d = data({
      configText: [
        "Options",
        `  DaemonSocketPath (dmsp)             /run/${marker}.sock`,
        "  UrlSigningKey (usk)                 s3cr3t-signing-value",
        "  DownstreamCachePurgeSecret (dcps)   hunter2",
        "  RedisPassword (rdp)                 p4ssw0rd",
        "  ApiToken (at)                       tok-123456",
        "  SomeCredential (sc)                 abc def",
        "  ProxyAuth (prxa)                    SessionCookie=c0okie-val",
        "  SomeFutureOption (sfo)              unknown-value",
      ].join("\n"),
    });
    const off = diagnosticsText(d, WHOLE);
    expect(off).not.toContain(marker);
    expect(off).not.toContain("DaemonSocketPath");
    expect(off).toContain("- the configuration text (its SHA-256 is above)\n");
    const on = diagnosticsText(d, WHOLE, { queryStrings: false, configText: true });
    expect(on).toContain("Configuration (values of options not known to be safe to share are replaced):\nOptions\n");
    expect(on).toContain(`  DaemonSocketPath (dmsp)             /run/${marker}.sock\n`);
    expect(on).toContain("  UrlSigningKey (usk)                 [redacted]\n");
    expect(on).toContain("  DownstreamCachePurgeSecret (dcps)   [redacted]\n");
    expect(on).toContain("  RedisPassword (rdp)                 [redacted]\n");
    expect(on).toContain("  ApiToken (at)                       [redacted]\n");
    expect(on).toContain("  SomeCredential (sc)                 [redacted]\n");
    expect(on).toContain("  ProxyAuth (prxa)                    [redacted]\n");
    expect(on).toContain("  SomeFutureOption (sfo)              [redacted]\n");
    for (const secret of ["s3cr3t-signing-value", "hunter2", "p4ssw0rd", "tok-123456", "abc def", "c0okie-val", "unknown-value"]) {
      expect(on).not.toContain(secret);
    }
    expect(on).toContain("- the values of options not known to be safe to share\n");
  });

  it("never carries cookies, authorization values or passwords in addresses", () => {
    const text = diagnosticsText(
      data({
        messages: [
          msg("warning", "request headers: Cookie: sid=abc123; theme=dark"),
          msg("warning", "Authorization: Bearer abcdefghijklmnopqrstuvwxyz0123"),
          msg("error", "fetch of https://admin:pa55word@origin.example.test/x failed"),
        ],
        configText: "ModPagespeedDomain https://user:topsecret@cdn.example.test/\nSet-Cookie: a=b",
      }),
      WHOLE,
      { queryStrings: false, configText: true },
    );
    for (const secret of ["sid=abc123", "abcdefghijklmnopqrstuvwxyz0123", "pa55word", "topsecret", "a=b"]) {
      expect(text).not.toContain(secret);
    }
    expect(text).toContain("Cookie: [redacted]");
    expect(text).toContain("https://admin:[redacted]@origin.example.test/x");
  });

  it("masks public client addresses in log lines, and says so", () => {
    const exposure = (client: string) =>
      `mod_pagespeed: admin handler 'pagespeed_admin' received request from ${client}; intended for loopback.`;
    const text = diagnosticsText(
      data({
        messages: [
          msg("warning", exposure("203.0.113.7")),
          msg("warning", exposure("2001:db8::1")),
          msg("warning", exposure("[2001:db8::2]:443 and 198.51.100.9:8080")),
          msg("warning", exposure("127.0.0.1")),
          msg("warning", exposure("10.1.2.3")),
          msg("error", "[Sat, 26 Sep 2026 10:04:00 GMT] [Error] [531] build 2.8.1 hash 0123456789abcdef0123456789abcdef"),
        ],
      }),
      WHOLE,
    );
    expect(text).toContain(`[warning] ${exposure("[address removed]")}\n`);
    expect(text).toContain("received request from [[address removed]]:443 and [address removed]:8080;");
    for (const kept of ["127.0.0.1", "10.1.2.3", "10:04:00 GMT", "2.8.1", "0123456789abcdef0123456789abcdef"]) {
      expect(text).toContain(kept);
    }
    expect(text).not.toMatch(/203\.0\.113\.7|2001:db8|198\.51\.100\.9/);
    expect(text).toContain("\n- client addresses in log lines\n");
  });
});

describe("redactConfig", () => {
  it("leaves no DaemonHtmlCachePolicy pattern in a bundle, on any line", () => {
    const patterns = ["/cart*", "/account/private-orders/*", "/members-only*", "/secret-launch/*"];
    const config = [
      "Options",
      "  DaemonHtmlCache (dhc)  serve-cached-html",
      `  DaemonHtmlCachePolicy (dhcp)  ${patterns[0]} off ${patterns[1]} off ${patterns[2]} off`,
      `  DaemonHtmlCachePolicyRefused (dhcpr)  ${patterns[3]} of: unknown key of`,
      "  FileCachePath (afcp)  /var/cache/x",
    ].join("\n");
    const redacted = redactConfig(config);
    expect(redacted).toContain("  DaemonHtmlCachePolicy (dhcp)  [redacted]");
    expect(redacted).toContain("  DaemonHtmlCachePolicyRefused (dhcpr)  [redacted]");
    expect(redacted).toContain("  FileCachePath (afcp)  /var/cache/x");
    const bundle = diagnosticsText(data({ configText: config }), WHOLE, { queryStrings: false, configText: true });
    for (const p of patterns) {
      expect(redacted.includes(p), p).toBe(false);
      expect(bundle.includes(p), p).toBe(false);
    }
  });
  it("keeps only the values of options known to be safe to share, in the module's option list", () => {
    expect(redactConfig("  FileCachePath (afcp)  /var/cache/x\n  SslCertDirectory (assld)  /etc/ssl")).toBe(
      "  FileCachePath (afcp)  /var/cache/x\n  SslCertDirectory (assld)  /etc/ssl",
    );
    expect(redactConfig("  CacheKeyPrefix (ckp)  abc")).toBe("  CacheKeyPrefix (ckp)  [redacted]");
    expect(redactConfig("  AdminPassword (ap)  x y z\n  FetchProxy (afp)  ***")).toBe(
      "  AdminPassword (ap)  [redacted]\n  FetchProxy (afp)  [redacted]",
    );
    expect(redactConfig("  MemcachedServers (ams)  cache1.internal:11211\n  NotAnOption (nao)  v")).toBe(
      "  MemcachedServers (ams)  [redacted]\n  NotAnOption (nao)  [redacted]",
    );
    expect(redactConfig("Version: 15: on\nFilters\nah\tAdd Head")).toBe("Version: 15: on\nFilters\nah\tAdd Head");
    expect(redactConfig("  RedisUser (rdu)  cache-user")).toBe("  RedisUser (rdu)  [redacted]");
  });
  it("keeps an experiment's numbers and filters, and an option value only when the option is safe to share", () => {
    expect(
      redactConfig(
        "Experiment id=7;slot=4;ga=UA-1-1;percent=50;level=CoreFilters;default;enabled=rj,ri;disabled=ah;" +
          "options=ImageMaxRewritesAtOnce=8,RedisUser=u,NotAnOption=v,2;matches_device_type=mobile",
      ),
    ).toBe(
      "Experiment id=7;slot=4;ga=UA-1-1;percent=50;level=CoreFilters;default;enabled=rj,ri;disabled=ah;" +
        "options=ImageMaxRewritesAtOnce=8,RedisUser=[redacted],NotAnOption=[redacted],[redacted];matches_device_type=mobile",
    );
    // A pair the module could not have stored replaces the rest of its options= field, and only that.
    expect(redactConfig("Experiment id=3;options=NotAnOption=x=y,EnableRewriting=leak;percent=5")).toBe(
      "Experiment id=3;options=[redacted];percent=5",
    );
    expect(redactConfig("Experiment id=4;options=ImageMaxRewritesAtOnce=8,5=10,EnableRewriting=on;percent=5")).toBe(
      "Experiment id=4;options=ImageMaxRewritesAtOnce=8,[redacted];percent=5",
    );
    expect(redactConfig("Experiment id=6;options=NotAnOption=x,EnableRewriting=on;percent=5")).toBe(
      "Experiment id=6;options=NotAnOption=[redacted],EnableRewriting=on;percent=5",
    );
    expect(redactConfig("Experiment id=5;percent=5;options=ImageMaxRewritesAtOnce=8;matches_device_type=mobile")).toBe(
      "Experiment id=5;percent=5;options=ImageMaxRewritesAtOnce=8;matches_device_type=mobile",
    );
    expect(redactConfig('Experiment id=2;percent=10;alternate_origin_domain="a.example:80":"10.0.0.5:8080";x y')).toBe(
      "Experiment id=2;percent=10;alternate_origin_domain=[redacted];[redacted]",
    );
  });
  it("reads an experiment that a module put on the same line as the section before it", () => {
    // The shape an older module writes: the caching wildcards and the proxy
    // suffix end without a newline, so the first experiment follows on their line.
    const config = [
      "Domain Lawyer",
      "  http://www.example.com/ Auth",
      "Proxy Suffix: .proxy.internalExperiment id=1;percent=15;options=RedisUser=u,ImageMaxRewritesAtOnce=8",
      "Override caching wildcards",
      "*.example.com/*A,Experiment id=2;percent=15;options=NotAnOption=secret",
      "Experiment id=3;percent=15;enabled=dj",
    ].join("\n");
    expect(redactConfig(config).split("\n")).toEqual([
      "Domain Lawyer",
      "  [redacted] Auth",
      "Proxy Suffix: [redacted]Experiment id=1;percent=15;options=RedisUser=[redacted],ImageMaxRewritesAtOnce=8",
      "Override caching wildcards",
      "[redacted]Experiment id=2;percent=15;options=NotAnOption=[redacted]",
      "Experiment id=3;percent=15;enabled=dj",
    ]);
  });
  it("keeps the shape of the Domain Lawyer mappings and replaces every domain and host", () => {
    const config = [
      "Options",
      "  FileCachePath (afcp)  /var/cache/x",
      "",
      "Domain Lawyer",
      "  http://www.example.com/ Auth RewriteDomain:http://cdn.example.com/ Shards:{http://s1.example.com/, http://s2.example.com/}",
      "  http://origin.internal:8080/ Auth OriginDomain:http://10.0.0.5:8080/ HostHeader:www.example.com",
      "  http://odd.example/ Something else",
      "Proxy Suffix: .proxy.internal",
      "",
      "Override caching wildcards",
      "  FileCachePath (afcp)  /kept",
    ].join("\n");
    expect(redactConfig(config).split("\n")).toEqual([
      "Options",
      "  FileCachePath (afcp)  /var/cache/x",
      "",
      "Domain Lawyer",
      "  [redacted] Auth RewriteDomain:[redacted] Shards:[redacted]",
      "  [redacted] Auth OriginDomain:[redacted] HostHeader:[redacted]",
      "  [redacted]",
      "Proxy Suffix: [redacted]",
      "",
      "Override caching wildcards",
      "  [redacted]",
    ]);
  });
  it("replaces the URL patterns of the cache invalidation, rejected request and caching wildcard sections", () => {
    const config = [
      "URL cache invalidation entries",
      "  http://www.example.com/private/*, 1700000000000 (ignores metadata cache)",
      "",
      "Rejected request map",
      " RejectedUrl *.internal.example/*D,*admin*D,",
      " UserAgent *bot*D,",
      " X-Odd/Header *x*D,",
      " lonely",
      "",
      "Override caching wildcards",
      "*.example.com/assets/*A,*D,",
      "Experiment id=3;percent=15;enabled=dj",
    ].join("\n");
    expect(redactConfig(config).split("\n")).toEqual([
      "URL cache invalidation entries",
      "  [redacted]",
      "",
      "Rejected request map",
      " RejectedUrl [redacted]",
      " UserAgent [redacted]",
      " [redacted]",
      " [redacted]",
      "",
      "Override caching wildcards",
      "[redacted]",
      "Experiment id=3;percent=15;enabled=dj",
    ]);
  });
});

describe("maskClientAddresses", () => {
  it("keeps loopback, private, link-local and unique-local addresses", () => {
    const kept = "127.0.0.1 10.1.2.3 172.18.0.4 192.168.1.1 169.254.1.1 ::1 fe80::1ff:fe23:4567:890a fd00::5";
    expect(maskClientAddresses(kept)).toBe(kept);
  });
  it("leaves times, versions, hashes and non-addresses alone", () => {
    const plain = "10:04:00 at 2026-10-02T10:25:51Z v2.8.1 1.2.3.4.5 999.1.1.1 abcd:ef sha deadbeef:cafe:1";
    expect(maskClientAddresses(plain)).toBe(plain);
  });
  it("masks public IPv4 and IPv6 addresses", () => {
    expect(maskClientAddresses("from 8.8.8.8, 2001:db8::1 and ::ffff:203.0.113.1")).toBe(
      "from [address removed], [address removed] and ::ffff:[address removed]",
    );
  });
  it("masks an IPv6 address that ends a sentence, short and full form", () => {
    expect(maskClientAddresses("received request from 2001:db8::1.")).toBe("received request from [address removed].");
    expect(maskClientAddresses("from 2001:0db8:0000:0000:0000:0000:0000:0001. Next")).toBe("from [address removed]. Next");
    expect(maskClientAddresses("from 2001:db8::1, then")).toBe("from [address removed], then");
  });
  it("keeps a mapped private IPv4 address as it is", () => {
    expect(maskClientAddresses("from ::ffff:192.168.1.1.")).toBe("from ::ffff:192.168.1.1.");
  });
});

describe("scrubSecrets and stripQueryStrings", () => {
  it("replace the whole password, also with a raw @, without a scheme or protocol-relative", () => {
    expect(scrubSecrets("http://user:p@ss@host.example/x")).toBe("http://user:[redacted]@host.example/x");
    expect(scrubSecrets("see //user:pass@cdn.example/x")).toBe("see //user:[redacted]@cdn.example/x");
    expect(scrubSecrets("redis user:pass@redis.local:6379 down")).toBe("redis user:[redacted]@redis.local:6379 down");
    expect(scrubSecrets("[Error] [531] mail a@b.example at 10:04:00")).toBe("[Error] [531] mail a@b.example at 10:04:00");
  });
  it("replace a password that has no user name", () => {
    expect(scrubSecrets("redis://:s3cret@redis.local:6379/0 down")).toBe("redis://:[redacted]@redis.local:6379/0 down");
    expect(scrubSecrets("connect :s3cret@redis.local:6379")).toBe("connect :[redacted]@redis.local:6379");
  });
  it("replace a password after a comma or semicolon, without a scheme", () => {
    expect(scrubSecrets("upstreams a.example,user:pass@redis.local:6379")).toBe(
      "upstreams a.example,user:[redacted]@redis.local:6379",
    );
    expect(scrubSecrets("cache=memcached;user:pass@mc.local:11211")).toBe("cache=memcached;user:[redacted]@mc.local:11211");
  });
  it("replace bearer tokens of any length", () => {
    expect(scrubSecrets("Bearer abc123")).toBe("Bearer [redacted]");
    expect(scrubSecrets("sent bearer x.y-z_1 to origin")).toBe("sent bearer [redacted] to origin");
    expect(scrubSecrets("Bearer eyJhbGciOiJIUzI1NiJ9.e30.sig")).toBe("Bearer [redacted]");
  });
  it("strip path parameters and fragments, and leave the query string to stripQueryStrings", () => {
    expect(stripUrlParameters("/a.css;jsessionid=ABC123?x=1 and /b;JSESSIONID=Z9")).toBe(
      "/a.css;[parameters removed]?x=1 and /b;[parameters removed]",
    );
    expect(stripUrlParameters("see https://a.example/p;v=1/q.js#access_token=abc.")).toBe(
      "see https://a.example/p;[parameters removed]/q.js#[fragment removed].",
    );
    expect(stripQueryStrings(stripUrlParameters("/p?x=1#f and /q#"))).toBe("/p?[query removed]#[fragment removed] and /q#");
    const plain = "[Error] [531] 10:04:00; data:image/png;base64,AA== at /var/log/a.log; done";
    expect(stripUrlParameters(plain)).toBe(plain);
  });
  it("replace the value of a field whose name ends like a secret", () => {
    expect(scrubSecrets("fetch failed: token=abc123&page=2")).toBe("fetch failed: token=[redacted]&page=2");
    expect(scrubSecrets("api_key: k-99 then")).toBe("api_key: [redacted] then");
    expect(scrubSecrets('{"password": "hunter2", "user": "ann"}')).toBe('{"password": [redacted], "user": "ann"}');
    expect(scrubSecrets("x-auth=s3cr3t; session_cookie='c v'; client_secret=z")).toBe(
      "x-auth=[redacted]; session_cookie=[redacted]; client_secret=[redacted]",
    );
    expect(scrubSecrets("Cookie: sid=abc")).toBe("Cookie: [redacted]");
    expect(scrubSecrets("sig=a1 X-Amz-Signature=b2 session=c3 PHPSESSID=d4 JSESSIONID=e5 session_id=f6 sid: g7")).toBe(
      "sig=[redacted] X-Amz-Signature=[redacted] session=[redacted] PHPSESSID=[redacted] JSESSIONID=[redacted] " +
        "session_id=[redacted] sid: [redacted]",
    );
    const plain = "Key counters (since the web server started or reloaded):\n  keyword: css\n  page=2 monkeys: 3 cache_hits: 4";
    expect(scrubSecrets(plain)).toBe(plain);
  });
  it("keep a cache key, and still replace a key", () => {
    const plain = "Cache key: rname/ic_x/http://a.example/b.png, cache_key=c1 CacheKey: k2";
    expect(scrubSecrets(plain)).toBe(plain);
    expect(scrubSecrets("Cache key: http://a.example/b.png?token=t1 and cache_key=api_key=k1")).toBe(
      "Cache key: http://a.example/b.png?token=[redacted] and cache_key=api_key=[redacted]",
    );
    // Inside a query string that is kept, and when query strings are removed.
    expect(scrubSecrets("fetch /a.css?cache_key=token=t2&x=1 failed")).toBe("fetch /a.css?cache_key=token=[redacted]&x=1 failed");
    expect(stripQueryStrings(scrubSecrets("fetch /a.css?cache_key=token=t2 failed"))).toBe("fetch /a.css?[query removed] failed");
    expect(scrubSecrets("key: k1 api_key=k2 signing key: k3")).toBe("key: [redacted] api_key=[redacted] signing key: [redacted]");
  });
  it("keep the cache's count of updated keys, and nothing else after that word", () => {
    const plain = "  updating an existing key: 12\n  inserts: 3";
    expect(scrubSecrets(plain)).toBe(plain);
    expect(scrubSecrets("updating an existing key: k3y")).toBe("updating an existing key: [redacted]");
    expect(scrubSecrets("signing key: 12")).toBe("signing key: [redacted]");
  });
  it("leave ordinary text alone", () => {
    const plain = "Purging: on; 3 URLs in the purge set\n/var/cache/mod_pagespeed/ is fine? yes.";
    expect(scrubSecrets(plain)).toBe(plain);
    expect(stripQueryStrings(plain)).toBe(plain);
  });
  it("strip a query string up to the fragment and keep closing punctuation", () => {
    expect(stripQueryStrings("(see https://a.example/p?x=1).")).toBe("(see https://a.example/p?[query removed]).");
    expect(stripQueryStrings("/p?x=1#f")).toBe("/p?[query removed]#f");
    expect(stripQueryStrings("[see /p?x=1].")).toBe("[see /p?[query removed]].");
  });
  it("strip the whole query when it holds brackets of its own", () => {
    expect(stripQueryStrings(scrubSecrets("fetch /a?token=t1 failed"))).toBe("fetch /a?[query removed] failed");
    expect(stripQueryStrings("/a?token=[redacted]")).toBe("/a?[query removed]");
    expect(stripQueryStrings("(see /a?f[0]=1).")).toBe("(see /a?[query removed]).");
    expect(stripQueryStrings("/a?f(x)")).toBe("/a?[query removed]");
    expect(stripUrlParameters("/a;v=[1] next")).toBe("/a;[parameters removed] next");
  });
});

describe("KEY_COUNTERS", () => {
  it("names counters an Apache server reports", () => {
    const names = new Set<string>(
      JSON.parse(readFileSync(new URL("../../../test-fixtures/stat-names.apache-2.8.1.fixture.json", import.meta.url), "utf8")),
    );
    expect(KEY_COUNTERS.length).toBe(13);
    for (const n of KEY_COUNTERS) expect(names.has(n), n).toBe(true);
  });
});

describe("healthChecks and cacheOf", () => {
  it("read every check with its verdict", () => {
    expect(healthChecks({ checks: { a: { pass: true }, b: { pass: false }, c: false, d: true, e: "odd" } })).toEqual([
      { name: "a", pass: true },
      { name: "b", pass: false },
      { name: "c", pass: false },
      { name: "d", pass: true },
      { name: "e", pass: null },
    ]);
    expect(healthChecks(null)).toEqual([]);
  });
  it("read the caches, the backend lines and the purge switch", () => {
    expect(
      cacheOf({ caches: [{ name: "HTTP", summary: "Stats(\nFile)" }], backend_stats: "\nA: 1\n\nB: 2\n", purge_enabled: false }),
    ).toEqual({ caches: [{ name: "HTTP", summary: "Stats(\nFile)" }], backend: ["A: 1", "B: 2"], purgeEnabled: false });
    expect(cacheOf({})).toEqual({ caches: [], backend: [], purgeEnabled: null });
  });
});

describe("diagnosticsFileName", () => {
  it("is safe on every file system", () => {
    expect(diagnosticsFileName(AT)).toBe("mod_pagespeed-diagnostics-2026-10-02T10-25-51Z.txt");
  });
});

describe("optimizerLine", () => {
  const fulfilled = (value: DaemonHealthResponse): PromiseSettledResult<DaemonHealthResponse> => ({ status: "fulfilled", value });
  const rejected = (reason: unknown): PromiseSettledResult<DaemonHealthResponse> => ({ status: "rejected", reason });
  it("names the version and commit, or why there is none", () => {
    expect(optimizerLine(fulfilled({ status: "ok", version: "2.1.0", git_commit: "affafd3" }))).toBe("2.1.0 (affafd3)");
    expect(optimizerLine(fulfilled({ status: "ok", version: "2.1.0" }))).toBe("2.1.0");
    expect(optimizerLine(fulfilled({ status: "ok" }))).toBe("answering, version not reported");
    expect(optimizerLine(rejected(new ApiError(503, "daemon_not_configured")))).toBe("not configured");
    expect(optimizerLine(rejected(new ApiError(404, "Unknown admin page")))).toBe("not configured");
    expect(optimizerLine(rejected(new ApiError(502, "daemon_unreachable")))).toBe("configured, not answering");
    expect(optimizerLine(rejected(new ApiError(501, "endpoint_unsupported_by_daemon")))).toBe("too old to report its version");
    expect(optimizerLine(rejected(new NetworkError()))).toBe("did not answer");
    expect(optimizerLine(rejected("odd"))).toBe("did not answer");
  });
});

describe("configHash", () => {
  it("hashes the effective configuration, else the server's, else nothing", () => {
    expect(configHash({ config: "a", effective_config: "abc" })).toBe(
      "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad",
    );
    expect(configHash({ config: "abc", effective_config: "" })).toBe(
      "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad",
    );
    expect(configHash({ config: "" })).toBe(EMPTY_SHA);
    expect(configHash({})).toBeNull();
    expect(configHash(null)).toBeNull();
    expect(configHash("text")).toBeNull();
  });
});

describe("collectDiagnostics", () => {
  const ctx = { build: "v1.16.0", userAgent: "UA/1", server: "nginx" as const };
  const api = (over: Partial<DiagnosticsApi> = {}): DiagnosticsApi => ({
    getConfig: async () => ({ config: "", effective_config: "abc", per_host_statistics: true }),
    getStats: async () => ({ variables: { page_load_count: 7, process_start_ms: AT - 60_000 }, maxlength: 60 }),
    daemonHealth: async () => ({ status: "ok", version: "2.1.0", git_commit: "affafd3", checks: { cache_open: { pass: true } } }),
    daemonStats: async () => ({ started_at_ms: AT - 120_000 }),
    getMessages: async () => ({ scope: "process", next: 1, messages: [{ timestamp: 0, severity: "error", message: "boom" }] }),
    getCacheStructure: async () => ({ caches: [{ name: "HTTP", summary: "File" }], purge_enabled: true }),
    getPurgeSet: async () => ({ purge_set: ["https://a.example/x"], global_invalidation_timestamp_ms: AT - 1000 }),
    ...over,
  });
  it("names the web server from the /config answer, over what the page was handed", async () => {
    const getConfig = async () => ({ config: "", per_host_statistics: true, server_type: "apache" });
    const text = diagnosticsText(await collectDiagnostics(api({ getConfig }), ctx, () => AT), WHOLE);
    expect(text).toContain("Web server: Apache (reported by the module)\n");
    const envoy = async () => ({ config: "", per_host_statistics: true, server_type: "envoy" });
    expect(diagnosticsText(await collectDiagnostics(api({ getConfig: envoy }), { ...ctx, server: null }, () => AT), WHOLE)).toContain(
      "Web server: Envoy (reported by the module)\n",
    );
    expect(diagnosticsText(await collectDiagnostics(api(), { ...ctx, server: null }, () => AT), WHOLE)).toContain(
      "Web server: not reported\n",
    );
  });

  it("reads each source once and gathers the bundle's inputs", async () => {
    const d = await collectDiagnostics(api(), ctx, () => AT);
    const text = diagnosticsText(d, WHOLE);
    expect(text).toContain("Web server: nginx (reported by the module)\n");
    expect(text).toContain("Browser: UA/1\n");
    expect(text).toContain("Module started: 2026-10-02T10:24:51.000Z (running for 1 min)\n");
    expect(text).toContain("Optimizer: 2.1.0 (affafd3)\n");
    expect(text).toContain("Optimizer started: 2026-10-02T10:23:51.000Z (running for 2 min)\n");
    expect(text).toContain("Configuration SHA-256: ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad\n");
    expect(text).toContain("Optimizer checks:\n  cache_open: pass\n");
    expect(text).toContain("  page_load_count: 7\n");
    expect(text).toContain("Caches:\n  HTTP: File\n");
    expect(text).toContain("Purging: on; entire cache last purged: 2026-10-02T10:25:50.000Z; 1 URL in the purge set\n");
    expect(text).not.toContain("a.example");
    expect(text).toContain("[error] boom\n");
    expect(d.findings).not.toBeNull();
  });
  it("reads the message log once, as the plain list, and still finds an exposed console in it", async () => {
    let grouped = 0;
    let plain = 0;
    const line =
      "mod_pagespeed: admin handler 'pagespeed_admin' received request from 203.0.113.7; intended for loopback. " +
      "Restrict access at the web-server layer.";
    const reader = {
      ...api({
        getMessages: async () => {
          plain++;
          return { scope: "process", next: 1, messages: [{ timestamp: AT - 1000, severity: "warning", message: line }] };
        },
      }),
      getMessageGroups: async () => {
        grouped++;
        return { groups: [] };
      },
    };
    const d = await collectDiagnostics(reader, ctx, () => AT);
    expect(grouped).toBe(0);
    expect(plain).toBe(1);
    expect(d.findings?.map((f) => f.label)).toContain("Admin console reachable from the network");
    expect(diagnosticsText(d, WHOLE)).not.toContain("203.0.113.7");
  });

  it("never includes the configuration text by default, only its fingerprint", async () => {
    const marker = "pagespeed-config-marker-7f3a";
    const d = await collectDiagnostics(
      api({ getConfig: async () => ({ config: `ModPagespeedDomain ${marker}-a`, effective_config: `DownstreamCachePurgeLocationPrefix ${marker}-b`, per_host_statistics: true }) }),
      ctx,
      () => AT,
    );
    const text = diagnosticsText(d, WHOLE);
    expect(text).toMatch(/^Configuration SHA-256: [0-9a-f]{64}$/m);
    expect(text).not.toContain(marker);
    expect(text).not.toContain("ModPagespeedDomain");
    expect(text).not.toContain("DownstreamCachePurgeLocationPrefix");
    expect(diagnosticsText(d, WHOLE, { queryStrings: false, configText: true })).toContain(`DownstreamCachePurgeLocationPrefix ${marker}-b`);
  });
  it("still produces a bundle when every read fails or answers junk", async () => {
    const fail = (status: number, text: string) => async () => {
      throw new ApiError(status, text);
    };
    const d = await collectDiagnostics(
      api({
        getConfig: fail(500, "x"),
        getStats: fail(500, "x"),
        daemonHealth: fail(502, "daemon_unreachable"),
        daemonStats: fail(502, "daemon_unreachable"),
        getMessages: async () => null as unknown as never,
        getCacheStructure: fail(403, "x"),
        getPurgeSet: fail(403, "x"),
      }),
      ctx,
      () => AT,
    );
    const text = diagnosticsText(d, WHOLE);
    expect(text).toContain("Optimizer: configured, not answering\n");
    expect(text).toContain("Configuration SHA-256: could not be read");
    expect(text).toContain("Findings: could not be read");
    expect(text).toContain("Optimizer checks: could not be read");
    expect(text).toContain("Caches: could not be read");
    expect(text).toContain("Warnings and errors: none in the log");
  });
});

describe("copyText", () => {
  it("uses the clipboard when it accepts", async () => {
    let copied = "";
    expect(await copyText("hello", { writeText: async (t) => void (copied = t) }, undefined)).toBe(true);
    expect(copied).toBe("hello");
  });
  it("falls back to a selected textarea, and removes it again", async () => {
    const calls: string[] = [];
    const area = {
      value: "",
      style: {} as Record<string, string>,
      setAttribute: () => calls.push("readonly"),
      select: () => calls.push("select"),
      remove: () => calls.push("remove"),
    };
    const doc = {
      createElement: () => area,
      body: { appendChild: () => calls.push("append") },
      execCommand: (c: string) => (calls.push(c), true),
    } as unknown as Document;
    const refusing = { writeText: async () => Promise.reject(new Error("denied")) };
    expect(await copyText("hello", refusing, doc)).toBe(true);
    expect(area.value).toBe("hello");
    expect(calls).toEqual(["readonly", "append", "select", "copy", "remove"]);
  });
  it("reports failure when nothing can copy", async () => {
    expect(await copyText("hello", undefined, undefined)).toBe(false);
    const doc = {
      createElement: () => ({ value: "", style: {}, setAttribute() {}, select() {}, remove() {} }),
      body: { appendChild() {} },
      execCommand: () => false,
    } as unknown as Document;
    expect(await copyText("hello", undefined, doc)).toBe(false);
  });
});

// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.

import { describe, expect, it } from "vitest";
import type { ActiveAlert } from "$lib/alerts";
import { ADDRESS_REMOVED, QUERY_REMOVED, REDACTED } from "./diagnostics";
import { findingCopyText, logEntriesFileName, logEntriesText, redactForSharing, urlAnswerText } from "./share-text";

const AT = Date.UTC(2026, 0, 2, 3, 4, 5);

describe("text handed out of the console", () => {
  it("is redacted as the diagnostics bundle is", () => {
    const text = redactForSharing(
      "received request from 2001:db8::1.\nGET https://site-a.test/a.png?token=abc;jsessionid=1\nCookie: session=xyz\nDaemonHtmlCachePolicy /private/",
    );
    expect(text).toContain(`received request from ${ADDRESS_REMOVED}.`);
    expect(text).toContain(`https://site-a.test/a.png${QUERY_REMOVED}`);
    expect(text).not.toContain("abc");
    expect(text).not.toContain("xyz");
    expect(text).toContain(REDACTED);
    expect(text).not.toContain("/private/");
  });

  it("copies a finding with its fix, its log lines, the console version and the time", () => {
    const finding: ActiveAlert = {
      id: "fetch-failures",
      label: "Fetch failures",
      severity: "warning",
      message: "3 fetches failed.",
      fix: "Check that the origin answers.",
      details: ["fetch of https://site-a.test/x.css?k=1 failed from 198.51.100.7"],
      since: AT,
    };
    expect(findingCopyText(finding, "2.13.0", AT)).toBe(
      [
        "Fetch failures",
        "3 fetches failed.",
        "Fix: Check that the origin answers.",
        "Evidence:",
        `  fetch of https://site-a.test/x.css${QUERY_REMOVED} failed from ${ADDRESS_REMOVED}`,
        "Console: 2.13.0",
        "Time: 2026-01-02T03:04:05.000Z",
        "",
      ].join("\n"),
    );
    expect(findingCopyText({ ...finding, details: [] }, "dev", AT)).not.toContain("Evidence:");
  });

  it("copies a URL's answer: the verdict, the sizes and the reasons", () => {
    const text = urlAnswerText(
      {
        url: "https://site-a.test/hero.png?v=2",
        verdict: "Optimized. Browsers that accept WebP get 30.3 KB instead of 44.2 KB, 31.5% smaller.",
        holds: ["Stored page: Not found.", "Optimized files: Found. 1 optimized copy (WebP)."],
        sizes: "Browsers that accept WebP get 30.3 KB. The original is 44.2 KB.",
        reasons: [],
      },
      "2.13.0",
      AT,
    );
    expect(text.split("\n").slice(0, 6)).toEqual([
      `URL: https://site-a.test/hero.png${QUERY_REMOVED}`,
      "Optimized. Browsers that accept WebP get 30.3 KB instead of 44.2 KB, 31.5% smaller.",
      "Browsers that accept WebP get 30.3 KB. The original is 44.2 KB.",
      "What the cache holds:",
      "  Stored page: Not found.",
      "  Optimized files: Found. 1 optimized copy (WebP).",
    ]);
    expect(text).not.toContain("Reasons:");
  });

  it("writes the shown log entries one per line, redacted, under a safe file name", () => {
    const text = logEntriesText(
      [
        { ts: AT, source: "module", level: "warning", text: "slow from 203.0.113.9" },
        { ts: null, source: "optimizer", level: "error", text: "two\nlines" },
      ],
      "2.13.0",
      AT,
    );
    expect(text).toContain(`2026-01-02T03:04:05.000Z module warning slow from ${ADDRESS_REMOVED}`);
    expect(text).toContain("- optimizer error two lines");
    expect(text.split("\n")[0]).toBe("Log entries shown in the console (2)");
    expect(logEntriesFileName(AT)).toBe("log-entries-2026-01-02T03-04-05Z.txt");
  });
});

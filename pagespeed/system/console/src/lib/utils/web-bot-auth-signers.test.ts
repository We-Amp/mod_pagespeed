// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.

import { describe, expect, it } from "vitest";
import {
  SIGNERS_TEXT,
  signerBreakdownView,
  signerCount,
  signerLead,
  signerPrecisionLabel,
  signersSeen,
} from "./web-bot-auth-signers";

describe("signerCount", () => {
  it("reads a number as an exact count and a tier as a range", () => {
    expect(signerCount(1234)).toEqual({ rank: 1234, text: "1,234", zero: false });
    expect(signerCount(0)).toEqual({ rank: 0, text: "0", zero: true });
    expect(signerCount("1k-10k")).toEqual({ rank: 1000, text: "1k–10k", zero: false });
    expect(signerCount("1M+")).toEqual({ rank: 1_000_000, text: "1M+", zero: false });
    expect(signerCount("0")).toEqual({ rank: 0, text: "0", zero: true });
  });
  it("is null for a missing or malformed count", () => {
    expect(signerCount(undefined)).toBeNull();
    expect(signerCount(-1)).toBeNull();
    expect(signerCount(Number.NaN)).toBeNull();
    expect(signerCount("")).toBeNull();
    expect(signerCount({})).toBeNull();
  });
});

describe("signerBreakdownView", () => {
  it("is null for no answer or one that is not the breakdown", () => {
    expect(signerBreakdownView(null)).toBeNull();
    expect(signerBreakdownView({})).toBeNull();
    expect(signerBreakdownView({ counting: "yes" })).toBeNull();
  });

  it("says when the server does not count", () => {
    expect(signerBreakdownView({ counting: false, exact: true, scope: "server" })).toEqual({ counting: false });
  });

  it("public tiers: rows by tier, no keys and no claimed hosts even if sent", () => {
    const view = signerBreakdownView({
      counting: true,
      exact: false,
      verified_total: "100-999",
      signers: [
        { signer: "agent-b.example", directory: "agent-b.example", count: "1-99" },
        { signer: "Agent C", name: "Agent C", directory: "agent-c.example", count: "100-999", key: "k1" },
      ],
      other_verified: "0",
      unknown_signer_total: "1-99",
      unknown_signers: [{ claimed_host: "x.example", count: 3 }],
    });
    if (view === null || !view.counting) throw new Error("expected a counting view");
    expect(view.exact).toBe(false);
    expect(view.rows.map((r) => [r.label, r.directory, r.key, r.count.text])).toEqual([
      ["Agent C", "agent-c.example", null, "100–999"],
      ["agent-b.example", null, null, "1–99"],
    ]);
    expect(view.other).toBeNull();
    expect(view.unknown.text).toBe("1–99");
    expect(view.claimedHosts).toEqual([]);
    expect(view.otherHosts).toBeNull();
    expect(signersSeen(view)).toBe(true);
  });

  it("restricted exact: numbers, keys, and unknown signers by claimed host", () => {
    const view = signerBreakdownView({
      counting: true,
      exact: true,
      verified_total: 32,
      signers: [
        { signer: "agent-a.example", directory: "agent-a.example", key: "kA", count: 4 },
        { signer: "hash:19bf00", key: "hash:19bf00", count: 19 },
      ],
      other_verified: 9,
      unknown_signer_total: 7,
      unknown_signers: [
        { claimed_host: "a.example", count: 2 },
        { claimed_host: "b.example", count: 5 },
      ],
      unknown_signer_other_hosts: 0,
      unknown_signer_no_claimed_host: 0,
    });
    if (view === null || !view.counting) throw new Error("expected a counting view");
    expect(view.rows.map((r) => [r.label, r.directory, r.key, r.count.text])).toEqual([
      ["hash:19bf00", null, null, "19"],
      ["agent-a.example", null, "kA", "4"],
    ]);
    expect(view.other?.text).toBe("9");
    expect(view.claimedHosts.map((h) => [h.host, h.count.text])).toEqual([
      ["b.example", "5"],
      ["a.example", "2"],
    ]);
    expect(view.otherHosts).toBeNull();
    expect(view.noClaimedHost).toBeNull();
  });

  it("empty: counting, nothing counted yet", () => {
    const view = signerBreakdownView({
      counting: true,
      exact: false,
      verified_total: "0",
      signers: [],
      other_verified: "0",
      unknown_signer_total: "0",
    });
    expect(view).not.toBeNull();
    expect(signersSeen(view)).toBe(false);
  });

  it("keeps hostile text as text and drops malformed rows", () => {
    const view = signerBreakdownView({
      counting: true,
      exact: true,
      signers: [
        { signer: "<img src=x onerror=alert(1)> & 'q'", count: 1 },
        { signer: 5, count: 1 },
        { signer: "no count" },
        null,
      ],
    });
    if (view === null || !view.counting) throw new Error("expected a counting view");
    expect(view.rows.map((r) => r.label)).toEqual(["<img src=x onerror=alert(1)> & 'q'"]);
  });
});

describe("signerPrecisionLabel", () => {
  it("names the form of the counts", () => {
    expect(signerPrecisionLabel(true, false)).toBe(SIGNERS_TEXT.exact);
    // A coarse answer on the whole-server console means public access; elsewhere the per-host console.
    expect(signerPrecisionLabel(false, true)).toBe("Approximate (public console)");
    expect(signerPrecisionLabel(false, false)).toBe("Approximate (per-host console)");
  });
});

describe("signerLead", () => {
  const view = (over: Record<string, unknown>) => {
    const v = signerBreakdownView({ counting: true, exact: false, verified_total: "1-99", ...over });
    if (v === null) throw new Error("expected a view");
    return v;
  };
  it("never says the counts started with the web server: the counter file keeps them across restarts", () => {
    const lead = "Requests whose Web Bot Auth signature verified, by the signer whose key verified it.";
    expect(signerLead(view({ since: "2026-12-01" }), true)).toBe(`${lead} Counted since 2026-12-01, across web server restarts.`);
    expect(signerLead(view({}), true)).toBe(`${lead} Counted over time; kept across web server restarts.`);
    expect(signerLead(view({ since: "yesterday" }), true)).toBe(`${lead} Counted over time; kept across web server restarts.`);
    for (const s of [signerLead(view({}), true), signerLead(view({ since: "2026-12-01" }), false)]) expect(s).not.toMatch(/web server started/);
  });
  it("on a per-host console, says the counts are the whole server's", () => {
    expect(signerLead(view({ scope: "server" }), false)).toMatch(/ Counts are for the whole server\.$/);
    expect(signerLead(view({ scope: "server" }), true)).not.toMatch(/whole server/);
    expect(signerLead(view({}), false)).not.toMatch(/whole server/);
    expect(signerLead({ counting: false }, false)).toBe("");
  });
});

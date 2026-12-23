// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.

import { describe, expect, it } from "vitest";
import type { RulePackDecisionRow, RulePacksResponse } from "$lib/api/types";
import {
  NO_FILTERS,
  distinctValues,
  filterRows,
  packStateInfo,
  packEvidence,
  rulePacksLead,
  rulePacksView,
  shownHost,
  tailPackOptions,
  tailStatusText,
  withQuery,
} from "./rule-packs";

const base: RulePacksResponse = {
  schema: 1,
  scope: "vhost",
  host: "t.test",
  generated_at: "2026-10-11T12:00:05Z",
  configuration: { filter_enabled: true, rule_pack_files: ["/p/a.json"], rule_pack_mode: "report", rule_pack_require_signed: false },
  packs: [],
  overlap_warnings: [],
  counters: { rule_pack_pages_evaluated: 3, rule_pack_actions_applied: 1 },
  decisions: { date: "2026-10-11", pack: null, limit: 100, status: "ok", error: null, rows: [] },
};

describe("virtual hosts on the whole-server page", () => {
  const vhost = {
    host: "demo.test:80",
    filter_enabled: true,
    rule_pack_mode: "enforce",
    rule_pack_require_signed: true,
    packs: [{ position: 0, file: "/p/demo.json", state: "loaded", id: "demo-pack", version: "1.0.0" }],
  };
  const global: RulePacksResponse = {
    ...base,
    scope: "global",
    configuration: { filter_enabled: false, rule_pack_files: [], rule_pack_mode: "report", rule_pack_require_signed: false },
    vhosts: [vhost],
  };

  it("a host's pack means packs are configured, even with none server-wide", () => {
    const v = rulePacksView(global);
    expect(v.noneConfigured).toBe(false);
    expect(v.vhosts).toHaveLength(1);
    expect(v.vhosts[0]).toMatchObject({ host: "demo.test:80", filterEnabled: true, mode: "enforce", requireSigned: true, files: ["/p/demo.json"] });
    expect(v.vhosts[0].packs[0].state.label).toBe("loaded");
  });

  it("is none configured only when neither the server nor a host has a pack", () => {
    expect(rulePacksView({ ...global, vhosts: [] }).noneConfigured).toBe(true);
    expect(rulePacksView({ ...global, vhosts: undefined }).vhosts).toEqual([]);
  });

  it("the decision log can be read from a host's pack", () => {
    const v = rulePacksView({ ...global, packs: [{ position: 0, file: "/p/a.json", state: "loaded", id: "edge" }] });
    expect(tailPackOptions(v.packs, v.vhosts)).toEqual(["edge", "demo-pack"]);
    expect(tailPackOptions(v.packs)).toEqual(["edge"]);
  });
});

describe("rulePacksView", () => {
  it("refuses a schema it does not know", () => {
    expect(() => rulePacksView({ ...base, schema: 2 })).toThrow(/schema/);
    expect(() => rulePacksView({})).toThrow(/schema/);
  });

  it("a configured file the server has not read is 'not loaded yet', not 'none configured'", () => {
    const v = rulePacksView({ ...base, packs: [{ position: 0, file: "/p/a.json", state: "none", id: null }] });
    expect(v.notLoadedYet).toBe(true);
    expect(v.noneConfigured).toBe(false);
    expect(v.packs[0].state.label).toBe("not read by this process");
    expect(v.notLoadedYetInUse).toBe(false);
  });

  it("no files at all is 'none configured'", () => {
    const v = rulePacksView({ ...base, configuration: { ...base.configuration, rule_pack_files: [] } });
    expect(v.noneConfigured).toBe(true);
    expect(v.notLoadedYet).toBe(false);
  });

  it("a loaded pack is not 'not loaded yet'", () => {
    const v = rulePacksView({ ...base, packs: [{ file: "/p/a.json", state: "loaded", id: "edge-seo", version: "0.1.0" }] });
    expect(v.notLoadedYet).toBe(false);
    expect(v.packs[0].state.tone).toBe("success");
  });

  it("sorts the counters and keeps explicit nulls", () => {
    const v = rulePacksView(base);
    expect(v.counters?.map((c) => c.name)).toEqual(["rule_pack_actions_applied", "rule_pack_pages_evaluated"]);
    expect(rulePacksView({ ...base, counters: null }).counters).toBeNull();
  });

  it("reads a licence as metadata text and a missing one as null", () => {
    const v = rulePacksView({
      ...base,
      packs: [
        { file: "a", state: "loaded", id: "a", license: { label: "Example", expires: "2027-01-01", terms: null } },
        { file: "b", state: "loaded", id: "b", license: null },
      ],
    });
    expect(v.packs[0].license).toEqual({ label: "Example", expires: "2027-01-01", terms: null });
    expect(v.packs[1].license).toBeNull();
  });
});

describe("packStateInfo", () => {
  it("names every state the module reports", () => {
    expect(packStateInfo("loaded", true).tone).toBe("success");
    expect(packStateInfo("failed-keeping-earlier", true).tone).toBe("warning");
    expect(packStateInfo("refused", false).tone).toBe("error");
    expect(packStateInfo("duplicate-id", true).label).toBe("duplicate id");
    expect(packStateInfo("none", true).label).toBe("not loaded");
    expect(packStateInfo("future-state", true).label).toBe("future-state");
  });
});

describe("tail", () => {
  const rows: RulePackDecisionRow[] = [
    { pack_id: "edge-seo", action: "insert", reason: "missing", rule: "canonical-keep", host: "A.test" },
    { pack_id: "edge-seo", action: "none", reason: "present", rule: "title-keep", host: "b.test" },
    { pack_id: "house", action: "insert", reason: "missing", rule: "Robots-meta", host: "a.test" },
  ];

  it("filters by pack, action, reason, rule (substring, any case) and host", () => {
    expect(filterRows(rows, NO_FILTERS)).toHaveLength(3);
    expect(filterRows(rows, { ...NO_FILTERS, pack: "house" })).toHaveLength(1);
    expect(filterRows(rows, { ...NO_FILTERS, action: "insert" })).toHaveLength(2);
    expect(filterRows(rows, { ...NO_FILTERS, reason: "present" })).toHaveLength(1);
    expect(filterRows(rows, { ...NO_FILTERS, rule: "ROBOTS" })).toHaveLength(1);
    expect(filterRows(rows, { ...NO_FILTERS, host: "a.test" })).toHaveLength(2);
    expect(filterRows(rows, { ...NO_FILTERS, action: "insert", pack: "edge-seo" })).toHaveLength(1);
  });

  it("offers the distinct values sorted", () => {
    expect(distinctValues(rows, "pack_id")).toEqual(["edge-seo", "house"]);
    expect(distinctValues(rows, "action")).toEqual(["insert", "none"]);
  });

  it("explains why the tail is empty", () => {
    expect(tailStatusText("ok", null)).toBeNull();
    expect(tailStatusText("missing", null)).toMatch(/No decision log/);
    expect(tailStatusText("log_dir_not_set", null)).toMatch(/LogDir/);
    expect(tailStatusText("error", "denied")).toMatch(/denied/);
  });

  it("lists the loadable pack ids once, in load order", () => {
    const v = rulePacksView({
      ...base,
      packs: [
        { file: "a", state: "loaded", id: "x" },
        { file: "b", state: "duplicate-id", id: "x" },
        { file: "c", state: "none", id: null },
        { file: "d", state: "loaded", id: "y" },
      ],
    });
    expect(tailPackOptions(v.packs)).toEqual(["x", "y"]);
  });
});

describe("withQuery", () => {
  it("adds only the parameters that are set", () => {
    expect(withQuery("/a/rule_packs", { raw: "1", pack: "edge seo" })).toBe("/a/rule_packs?raw=1&pack=edge+seo");
    expect(withQuery("/a/rule_packs", { raw: "1", pack: null })).toBe("/a/rule_packs?raw=1");
    expect(withQuery("/a/rule_packs", { pack: null })).toBe("/a/rule_packs");
  });
});

describe("what is known of a pack the answering process has not read", () => {
  const unread = { position: 0, file: "/p/demo.json", state: "none", id: null };
  const row = (over: Partial<RulePackDecisionRow>): RulePackDecisionRow => ({
    pack_id: "edge-seo",
    pack_version: "0.1.0",
    host: "demo.test",
    at: "2026-12-20T13:22:00Z",
    action: "insert",
    reason: "missing",
    ...over,
  });
  const global: RulePacksResponse = {
    ...base,
    scope: "global",
    host: ":0",
    configuration: { filter_enabled: false, rule_pack_files: [], rule_pack_mode: "report", rule_pack_require_signed: false },
    vhosts: [{ host: "demo.test:0", filter_enabled: true, rule_pack_mode: "report", rule_pack_require_signed: false, packs: [unread] }],
    decisions: {
      date: "2026-12-20",
      pack: "edge-seo",
      limit: 1000,
      status: "ok",
      error: null,
      rows: [row({ at: "2026-12-20T13:22:00Z" }), row({ at: "2026-12-20T14:22:00Z" }), row({ at: "2026-12-20T10:00:00Z", pack_version: "0.0.9" })],
    },
  };

  it("drops only the port 0 the module gives a host with no port", () => {
    expect(shownHost("demo.test:0")).toBe("demo.test");
    expect(shownHost("demo.test:8080")).toBe("demo.test:8080");
    expect(shownHost("demo.test:80")).toBe("demo.test:80");
    expect(shownHost("demo.test")).toBe("demo.test");
  });

  it("a host's unread pack that its decisions show in use reads 'in use', with the newest row's id and version", () => {
    const v = rulePacksView(global);
    expect(v.vhosts[0].host).toBe("demo.test");
    const p = v.vhosts[0].packs[0];
    expect(p.state.label).toBe("in use");
    expect(p.state.tone).toBe("success");
    expect(p.state.explain).toMatch(/3 decisions of edge-seo/);
    expect(p.state.explain).toMatch(/has not read the file yet/);
    expect(p.evidence).toEqual({ id: "edge-seo", version: "0.1.0", decisions: 3, latestAt: "2026-12-20T14:22:00Z" });
    expect(tailPackOptions(v.packs, v.vhosts)).toEqual(["edge-seo"]);
  });

  it("a latest decision older than a few minutes reads 'used today'; at the read's limit, 'at least'", () => {
    const later = { ...global, generated_at: "2026-12-20T18:00:00Z" };
    const p = rulePacksView(later).vhosts[0].packs[0];
    expect(p.state.label).toBe("used today");
    expect(p.state.explain).toBe(
      "Today's decision log holds 3 decisions of edge-seo. The process that answered this page has not read the file yet, so the pack's details are not shown.",
    );
    const recent = rulePacksView({ ...global, generated_at: "2026-12-20T14:24:00Z" }).vhosts[0].packs[0];
    expect(recent.state.label).toBe("in use");
    expect(recent.state.explain).toMatch(/^Other processes of the web server are using it: today's decision log holds 3 decisions of edge-seo/);
    const full = rulePacksView({ ...later, decisions: { ...global.decisions, limit: 3 } }).vhosts[0].packs[0];
    expect(full.state.explain).toContain("holds at least 3 decisions of edge-seo");
    expect(full.evidence?.atLeast).toBe(true);
  });

  it("a chosen pack's log is no evidence: the default read's rows are used", () => {
    const chosen = { ...global, decisions: { ...global.decisions, pack: "house", rows: [row({ pack_id: "house" })] } };
    expect(rulePacksView(chosen, { rows: global.decisions!.rows!, limit: 1000 }).vhosts[0].packs[0].evidence?.id).toBe("edge-seo");
    expect(rulePacksView(chosen, { rows: [], limit: 1000 }).vhosts[0].packs[0].evidence).toBeNull();
  });

  it("rows of another host are no evidence", () => {
    const v = rulePacksView({ ...global, decisions: { ...global.decisions, rows: [row({ host: "other.test" })] } });
    expect(v.vhosts[0].packs[0].evidence).toBeNull();
    expect(v.vhosts[0].packs[0].state.label).toBe("not read by this process");
  });

  it("with two files in the scope, or rows of two packs, a row cannot be put down to one file", () => {
    const two = rulePacksView({ ...global, vhosts: [{ ...global.vhosts![0], packs: [unread, { ...unread, position: 1, file: "/p/b.json" }] }] });
    expect(two.vhosts[0].packs.every((p) => p.evidence === null)).toBe(true);
    expect(packEvidence([row({}), row({ pack_id: "house" })])).toBeNull();
    expect(packEvidence([])).toBeNull();
  });

  it("on a per-host page, the host's own unread file takes the evidence of every row", () => {
    const v = rulePacksView({ ...base, packs: [{ ...unread, file: "/p/a.json" }], decisions: { ...global.decisions } });
    expect(v.notLoadedYet).toBe(true);
    expect(v.notLoadedYetInUse).toBe(true);
    expect(v.packs[0].state.label).toBe("in use");
  });

  it("a host reached by an alias does not mark the server's own file in use under the host's pack", () => {
    // The host list names shop.test:443; its rows name the host the visitor asked for.
    const v = rulePacksView({
      ...global,
      packs: [{ ...unread, file: "/p/global.json" }],
      configuration: { ...global.configuration, rule_pack_files: ["/p/global.json"] },
      vhosts: [{ ...global.vhosts![0], host: "shop.test:443", packs: [{ ...unread, file: "/p/shop.json" }] }],
      decisions: { ...global.decisions, rows: [row({ host: "www.shop.test", pack_id: "shop-pack", pack_version: "1.0.0" }), row({ host: "www.shop.test", pack_id: "shop-pack", pack_version: "1.0.0" })] },
    });
    expect(v.packs[0].evidence).toBeNull();
    expect(v.packs[0].state.label).toBe("not read by this process");
    // With no host configuring packs, every row is the server's own file's.
    const only = rulePacksView({
      ...global,
      packs: [{ ...unread, file: "/p/global.json" }],
      configuration: { ...global.configuration, rule_pack_files: ["/p/global.json"] },
      vhosts: [],
    });
    expect(only.packs[0].evidence?.id).toBe("edge-seo");
  });

  it("a loaded pack keeps its own details, whatever the log says", () => {
    const v = rulePacksView({ ...base, packs: [{ file: "/p/a.json", state: "loaded", id: "x" }], decisions: { ...global.decisions } });
    expect(v.packs[0].evidence).toBeNull();
    expect(v.packs[0].state.label).toBe("loaded");
  });
});

describe("the page's first line", () => {
  const counters = {
    rule_pack_pages_evaluated: 99,
    rule_pack_pages_would_modify: 13,
    rule_pack_decisions_would_apply: 141,
    rule_pack_pages_modified: 0,
    rule_pack_decisions_applied: 0,
    rule_pack_loads: 17,
  };
  const vhostOnly: RulePacksResponse = {
    ...base,
    scope: "global",
    counters,
    configuration: { filter_enabled: false, rule_pack_files: [], rule_pack_mode: "report", rule_pack_require_signed: false },
    vhosts: [
      {
        host: "demo.test:0",
        filter_enabled: true,
        rule_pack_mode: "report",
        rule_pack_require_signed: false,
        packs: [{ position: 0, file: "/p/demo.json", state: "none", id: null }],
      },
    ],
  };

  it("says what is configured where, then what it did, from the counters", () => {
    expect(rulePacksLead(rulePacksView(vhostOnly), true)).toEqual({
      configured: "1 pack file on demo.test, in report mode.",
      effect: "99 pages evaluated since the web server started or reloaded: 141 changes would apply, on 13 pages; none applied.",
    });
  });

  it("a per-host page names its own scope", () => {
    const lead = rulePacksLead(rulePacksView({ ...base, counters }), false);
    expect(lead?.configured).toBe("1 pack file for this host, in report mode.");
    expect(lead?.effect).toMatch(/^99 pages evaluated on this host since the web server started or reloaded/);
  });

  it("applied changes, mixed modes and several hosts", () => {
    const v = rulePacksView({
      ...vhostOnly,
      configuration: { ...vhostOnly.configuration, rule_pack_files: ["/p/a.json"], rule_pack_mode: "enforce" },
      vhosts: [vhostOnly.vhosts![0], { ...vhostOnly.vhosts![0], host: "b.test:0" }],
      counters: { ...counters, rule_pack_decisions_applied: 1, rule_pack_pages_modified: 1, rule_pack_decisions_would_apply: 0 },
    });
    const lead = rulePacksLead(v, true);
    expect(lead?.configured).toBe("3 pack files for the whole server and on 2 hosts, in enforce and report modes.");
    expect(lead?.effect).toBe("99 pages evaluated since the web server started or reloaded: 1 change applied, on 1 page.");
  });

  it("nothing evaluated, no counters, nothing configured", () => {
    expect(rulePacksLead(rulePacksView({ ...vhostOnly, counters: { rule_pack_pages_evaluated: 0 } }), true)?.effect).toBe(
      "No page evaluated since the web server started or reloaded.",
    );
    expect(rulePacksLead(rulePacksView({ ...vhostOnly, counters: null }), true)?.effect).toBeNull();
    expect(rulePacksLead(rulePacksView({ ...vhostOnly, vhosts: [] }), true)).toBeNull();
  });

  it("a per-host page of a server with one set of counters says they are the whole server's", () => {
    const lead = rulePacksLead(rulePacksView({ ...base, counters }), false, false);
    expect(lead?.effect).toMatch(
      /^99 pages evaluated for the whole server since the web server started or reloaded \(this server keeps one set of counters, not one per host\):/,
    );
    expect(lead?.effect).not.toContain("on this host");
  });

  it("counters at 0 beside logged decisions: never a bare 'No page evaluated'", () => {
    const rows = [{ at: "2026-12-20T13:22:00Z", host: "demo.test", pack_id: "edge-seo" }];
    const v = rulePacksView({
      ...base,
      counters: { rule_pack_pages_evaluated: 0 },
      decisions: { date: "2026-12-20", pack: "edge-seo", limit: 1000, status: "ok", error: null, rows },
    });
    expect(rulePacksLead(v, false)?.effect).toBe(
      "The counters show no page evaluated on this host since the web server started or reloaded; the decision log below holds 1 decision.",
    );
    // At the read's limit the log may hold more.
    const full = rulePacksView({
      ...base,
      counters: { rule_pack_pages_evaluated: 0 },
      decisions: { date: "2026-12-20", pack: "edge-seo", limit: 2, status: "ok", error: null, rows: [rows[0], rows[0]] },
    });
    expect(rulePacksLead(full, false)?.effect).toContain("holds at least 2 decisions.");
  });

  it("pages evaluated with no change to make say so", () => {
    const lead = rulePacksLead(rulePacksView({ ...base, counters: { rule_pack_pages_evaluated: 5 } }), false);
    expect(lead?.effect).toBe("5 pages evaluated on this host since the web server started or reloaded: no rule changed a page or would have.");
  });
});

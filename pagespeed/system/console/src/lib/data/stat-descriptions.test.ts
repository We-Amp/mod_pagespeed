// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.

import { describe, it, expect } from "vitest";
import {
  NEUTRAL_STAT_DESCRIPTION,
  STAT_DESCRIPTIONS,
  STAT_FAMILY_DESCRIPTIONS,
  describeStat,
  statDescriptionSource,
} from "./stat-descriptions";
import statNames from "../../../test-fixtures/stat-names.fixture.json";
import apacheStatNames from "../../../test-fixtures/stat-names.apache-2.8.1.fixture.json";

/** Every counter name a captured server dump holds. */
const CAPTURED_NAMES = [...new Set([...(statNames as string[]), ...(apacheStatNames as string[])])];

describe("describeStat", () => {
  it("prefers an exact entry", () => {
    expect(describeStat("ipro_served")).toBe(STAT_DESCRIPTIONS["ipro_served"]);
    expect(statDescriptionSource("ipro_served")).toBe("exact");
  });

  it("falls back to the family for an unlisted member of a known family", () => {
    // Not an exact entry, but the recorder family covers it.
    const description = describeStat("ipro_recorder_brand_new_outcome");
    expect(description).toBe(familyText("ipro_recorder_"));
    expect(statDescriptionSource("ipro_recorder_brand_new_outcome")).toBe(
      "family",
    );
  });

  it("prefers the most specific family when families nest", () => {
    // Both "ipro_" and "ipro_recorder_" match; the longer prefix must win.
    expect(describeStat("ipro_recorder_brand_new_outcome")).not.toBe(
      familyText("ipro_"),
    );
    expect(describeStat("ipro_brand_new_outcome")).toBe(familyText("ipro_"));
  });

  it("falls back to a neutral description for an unknown counter", () => {
    expect(describeStat("totally_made_up_counter")).toBe(
      NEUTRAL_STAT_DESCRIPTION,
    );
    expect(statDescriptionSource("totally_made_up_counter")).toBe("none");
  });

  it("does not mistake an inherited object property for an entry", () => {
    // A counter named after something on Object.prototype must still get the
    // neutral text, not a function rendered as source.
    for (const name of ["toString", "constructor", "valueOf", "__proto__"]) {
      expect(describeStat(name), name).toBe(NEUTRAL_STAT_DESCRIPTION);
      expect(statDescriptionSource(name), name).toBe("none");
    }
  });

  it("never returns an empty description", () => {
    expect(describeStat("")).toBe(NEUTRAL_STAT_DESCRIPTION);
    expect(describeStat("x").length).toBeGreaterThan(0);
  });
});

describe("the description table", () => {
  it("has no empty or over-long entries", () => {
    for (const [name, text] of Object.entries(STAT_DESCRIPTIONS)) {
      expect(text.trim().length, `${name} is empty`).toBeGreaterThan(0);
      // Long enough to be a sentence, short enough for a tooltip and a
      // table cell.
      expect(text.length, `${name} is too long: ${text.length} chars`).toBeLessThanOrEqual(
        260,
      );
    }
    for (const [prefix, text] of STAT_FAMILY_DESCRIPTIONS) {
      expect(text.trim().length, `${prefix} is empty`).toBeGreaterThan(0);
      expect(text.length, `${prefix} is too long`).toBeLessThanOrEqual(320);
    }
  });

  it("writes prose, not counter names", () => {
    // Descriptions are searched alongside the names. An underscore in the
    // prose would be a counter name leaking in, which makes a name search
    // match unrelated rows.
    const offenders: string[] = [];
    for (const [name, text] of Object.entries(STAT_DESCRIPTIONS)) {
      if (text.includes("_")) offenders.push(name);
    }
    for (const [prefix, text] of STAT_FAMILY_DESCRIPTIONS) {
      if (text.includes("_")) offenders.push(prefix);
    }
    // The fallback is shown and searched like any other description.
    if (NEUTRAL_STAT_DESCRIPTION.includes("_")) {
      offenders.push("NEUTRAL_STAT_DESCRIPTION");
    }
    expect(offenders).toEqual([]);
  });

  it("lists every family prefix only once", () => {
    const prefixes = STAT_FAMILY_DESCRIPTIONS.map(([prefix]) => prefix);
    expect(prefixes).toEqual([...new Set(prefixes)]);
  });
});

describe("what the cache counters say the module does", () => {
  it("cache_deletes: a purge deletes nothing, so it normally stays at zero", () => {
    const text = describeStat("cache_deletes");
    expect(text).not.toMatch(/purge activity/i);
    expect(text).toContain("A purge does not delete entries, so this normally stays at zero.");
  });

  it("cache_flush_timestamp_ms: only the cache.flush file sets it, never a purge from the console", () => {
    expect(describeStat("cache_flush_timestamp_ms")).toContain(
      "Set only when the cache is cleared by touching the cache.flush file; purges from this console do not change it.",
    );
  });

  it("daemon_html_refused_budget: one budget per web server process, shared by its sites", () => {
    const text = describeStat("daemon_html_refused_budget");
    expect(text).toContain("one per web server process and shared by its sites");
    expect(text).not.toMatch(/whole web server process/i);
  });
});

describe("coverage of the counters a running server emits", () => {
  // test-fixtures/stat-names.fixture.json is captured from a running server.
  // Regenerate it with scripts/refresh-stat-fixture.sh when counters are added
  // or removed. It lives outside src/ deliberately: the console source hash
  // covers src/, so keeping the fixture out of it means refreshing the data
  // does not force a bundle rebuild.
  // stat-names.apache-2.8.1.fixture.json is the whole-server dump of an
  // Apache module 2.8.1 with the optimizer, rule packs and the HTML cache
  // report configured. Its beacon cohort counters have their present names.
  it("describes every counter in the captured statistics dumps exactly", () => {
    const misses = CAPTURED_NAMES.filter((name) => statDescriptionSource(name) !== "exact");
    expect(
      misses,
      `${misses.length} counter(s) from the captured statistics dumps have no ` +
        `exact description. Add an exact entry to stat-descriptions.ts:\n  ` +
        misses.join("\n  "),
    ).toEqual([]);
  });

  it("describes the optimizer library's API version gauge", () => {
    expect(statDescriptionSource("daemon_optimizer_api_minor")).toBe("exact");
  });

  it("captured a realistic dump, not a stub", () => {
    expect((statNames as string[]).length).toBeGreaterThan(200);
    expect((apacheStatNames as string[]).length).toBeGreaterThan(300);
  });
});

function familyText(prefix: string): string {
  const entry = STAT_FAMILY_DESCRIPTIONS.find(([p]) => p === prefix);
  if (!entry) throw new Error(`no family entry for ${prefix}`);
  return entry[1];
}

describe("the word optimizer", () => {
  // The optimizer is the separate service (About). Work the module does in
  // the web server is the module's or the rewriter's, never the optimizer's,
  // so a description names the optimizer only for its own counters (their
  // names say daemon or optimizer), or where it says the optimizer takes over.
  const SAYS_WHERE_THE_OPTIMIZER_TAKES_OVER = new Set(["ipro_recorder_"]);
  const namesService = (name: string) => /daemon|^optimizer_/.test(name) || SAYS_WHERE_THE_OPTIMIZER_TAKES_OVER.has(name);

  it("is the service in every counter's description", () => {
    const wrong = Object.entries(STAT_DESCRIPTIONS).filter(([name, text]) => /optimizer/i.test(text) && !namesService(name));
    expect(wrong.map(([name]) => name)).toEqual([]);
  });

  it("is the service in every family's description", () => {
    const wrong = STAT_FAMILY_DESCRIPTIONS.filter(([prefix, text]) => /optimizer/i.test(text) && !namesService(prefix));
    expect(wrong.map(([prefix]) => prefix)).toEqual([]);
  });
});

describe("counters the module added later", () => {
  it("describes the unknown-signer counter and the HTML cache's serve-gap gauges", () => {
    expect(statDescriptionSource("web_bot_auth_unknown_signer")).toBe("exact");
    expect(describeStat("web_bot_auth_unknown_signer")).toContain("names no key in any configured key source");
    expect(statDescriptionSource("daemon_html_serve_gap_library_missing")).toBe("family");
    expect(describeStat("daemon_html_serve_gap_worker_html_mode")).toContain("Unix seconds");
  });
});

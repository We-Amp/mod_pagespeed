// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.

import { describe, expect, it } from "vitest";
import { STAT_DESCRIPTIONS, statDescriptionSource } from "../data/stat-descriptions";
import { markdownUnconditionalView } from "./markdown-unconditional";

const P = "daemon_markdown_unconditional_";

describe("markdownUnconditionalView", () => {
  it("is null for a server without the counters", () => {
    expect(markdownUnconditionalView({ daemon_markdown_served: 3 })).toBeNull();
  });

  it("reads every bucket and adds them up", () => {
    const view = markdownUnconditionalView({
      [P + "hit"]: 60,
      [P + "miss_no_copy"]: 20,
      [P + "miss_no_page"]: 10,
      [P + "miss_stale_page"]: 10,
      [P + "excluded"]: 98,
      [P + "unmapped"]: 2,
    });
    expect(view).toEqual({
      total: 200,
      hit: 60,
      missNoCopy: 20,
      missNoPage: 10,
      missStalePage: 10,
      excluded: 98,
      unmapped: 2,
      hitPercent: 60,
      missNoCopyPerThousand: 100,
    });
  });

  it("has no rates before any request", () => {
    const view = markdownUnconditionalView({ [P + "hit"]: 0 });
    expect(view?.total).toBe(0);
    expect(view?.hitPercent).toBeNull();
    expect(view?.missNoCopyPerThousand).toBeNull();
  });

  it("leaves excluded requests out of the answered share", () => {
    const view = markdownUnconditionalView({ [P + "hit"]: 1, [P + "excluded"]: 9 });
    expect(view?.hitPercent).toBe(100);
    expect(view?.missNoCopyPerThousand).toBe(0);
  });

  it("ignores values that are not counts", () => {
    const view = markdownUnconditionalView({ [P + "hit"]: "5", [P + "miss_no_copy"]: -1, [P + "excluded"]: NaN });
    expect(view?.total).toBe(0);
  });
});

describe("the unconditional Markdown counters' descriptions", () => {
  it("describes every bucket", () => {
    for (const bucket of ["hit", "miss_no_copy", "miss_no_page", "miss_stale_page", "excluded", "unmapped"]) {
      const name = P + bucket;
      expect(statDescriptionSource(name), name).toBe("exact");
      expect(STAT_DESCRIPTIONS[name]!.length, name).toBeGreaterThan(10);
    }
  });
});

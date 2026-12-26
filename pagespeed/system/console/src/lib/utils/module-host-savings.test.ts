// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.

import { describe, expect, it } from "vitest";
import { ApiError, UnavailableError } from "$lib/api/client";
import type { SavingsByHostResponse } from "$lib/api/types";
import { figure } from "./delivered";
import { moduleHostRow, moduleHostSplit, ModuleHostSplitReader, mostlyOf, mostlyText, notSplitRemainder, SPLIT_READ_MS, SPLIT_REREAD_MIN_MS } from "./module-host-savings";

const row = (host: string, image: [number, number], css: [number, number] = [0, 0], js: [number, number] = [0, 0]) => ({
  host,
  image_served_original_bytes: image[0],
  image_served_optimized_bytes: image[1],
  css_served_original_bytes: css[0],
  css_served_optimized_bytes: css[1],
  javascript_served_original_bytes: js[0],
  javascript_served_optimized_bytes: js[1],
});

const ANSWER: SavingsByHostResponse = {
  per_host: true,
  scope: "global",
  limit: 20,
  hosts: [row("demo.example.test", [1_000_000, 100_000], [10_000, 5_000]), row("www.example.test", [0, 0], [0, 0], [20_000, 10_000])],
  other: { hosts: 3, image_served_original_bytes: 50_000, image_served_optimized_bytes: 40_000 },
};

describe("moduleHostSplit", () => {
  it("adds each host's three types, keeps the rest as other, and totals them", () => {
    const split = moduleHostSplit(ANSWER)!;
    expect(split.hosts.map((h) => [h.host, h.total.original, h.total.sent])).toEqual([
      ["demo.example.test", 1_010_000, 105_000],
      ["www.example.test", 20_000, 10_000],
    ]);
    expect(split.other).toMatchObject({ hosts: 3, total: { original: 50_000, sent: 40_000 } });
    expect(split.total.saved).toBe(905_000 + 10_000 + 10_000);
  });
  it("is no split for per-host statistics off, or an answer that is not one", () => {
    expect(moduleHostSplit({ per_host: false })).toBeNull();
    expect(moduleHostSplit(null)).toBeNull();
    expect(moduleHostSplit({ per_host: true } as SavingsByHostResponse)).toBeNull();
  });
  it("is no split with fewer than two named rows", () => {
    expect(moduleHostSplit({ per_host: true, hosts: [], other: { hosts: 0 } })).toBeNull();
    expect(moduleHostSplit({ per_host: true, hosts: [row("a.test", [1000, 500])], other: { hosts: 0 } })).toBeNull();
    // A row without a name does not count towards the two.
    expect(moduleHostSplit({ per_host: true, hosts: [row("a.test", [1000, 500]), row("", [10, 5])], other: { hosts: 0 } })).toBeNull();
    expect(moduleHostSplit({ per_host: true, hosts: [row("a.test", [1000, 500]), row("b.test", [10, 5])], other: { hosts: 0 } })?.hosts).toHaveLength(2);
  });
  it("finds a host's row by name, whatever its case", () => {
    expect(moduleHostRow(moduleHostSplit(ANSWER), "WWW.example.test")?.total.saved).toBe(10_000);
    expect(moduleHostRow(moduleHostSplit(ANSWER), "absent.test")).toBeNull();
  });
  it("matches a host the module names with a port, and adds up one host on two ports", () => {
    const ported = moduleHostSplit({
      per_host: true,
      hosts: [row("www.example.test:8080", [1000, 400]), row("www.example.test:8443", [500, 100]), row("other.example.test:8080", [70, 7])],
      other: { hosts: 0 },
    });
    const www = moduleHostRow(ported, "www.example.test");
    expect(www).not.toBeNull();
    expect(www!.host).toBe("www.example.test");
    expect([www!.total.original, www!.total.sent]).toEqual([1500, 500]);
    expect(moduleHostRow(ported, "other.example.test")?.total.saved).toBe(63);
    expect(moduleHostRow(ported, "example.test")).toBeNull();
  });
});

describe("mostlyText", () => {
  const split = moduleHostSplit(ANSWER)!;
  it("mostlyOf gives the host and its share apart, for a sentence that words them its own way", () => {
    expect(mostlyOf(split, split.total)).toEqual({ host: "demo.example.test", share: "98%" });
    expect(mostlyOf(split, figure(10_000_000, 1_000_000))).toBeNull();
  });
  it("names the host behind most of the whole figure, never rounding up to 100%", () => {
    // The whole figure is the split: 905,000 of 925,000.
    expect(mostlyText(mostlyOf(split, split.total))).toBe("mostly demo.example.test (98%)");
    // A host at all of the figure, or past it (the split is read apart from it), reads "over 99%".
    expect(mostlyText(mostlyOf(split, figure(1_010_000, 105_000)))).toBe("mostly demo.example.test (over 99%)");
    expect(mostlyText(mostlyOf(split, figure(100, 10)))).toBe("mostly demo.example.test (over 99%)");
  });
  it("takes the share of the whole figure, not of the listed hosts", () => {
    // Most of the figure comes from a host without statistics of its own: 905,000 of 9,000,000 is no "mostly".
    expect(mostlyText(mostlyOf(split, figure(10_000_000, 1_000_000)))).toBeNull();
    expect(mostlyText(mostlyOf(split, null))).toBeNull();
    expect(mostlyText(mostlyOf(split, figure(0, 0)))).toBeNull();
  });
  it("names no host where none dominates", () => {
    const even = moduleHostSplit({ per_host: true, hosts: [row("a.test", [1000, 500]), row("b.test", [1000, 500])], other: { hosts: 0 } })!;
    expect(mostlyText(mostlyOf(even, even.total))).toBeNull();
    expect(mostlyText(mostlyOf(null, figure(1000, 500)))).toBeNull();
  });
});

describe("notSplitRemainder", () => {
  const split = moduleHostSplit(ANSWER)!;
  it("is the part of the whole figure outside the split, from 5% of its originals", () => {
    // The split holds 1,080,000 of the originals and 155,000 of the sent bytes.
    const rest = notSplitRemainder(split, figure(2_080_000, 655_000));
    expect([rest?.original, rest?.sent, rest?.saved]).toEqual([1_000_000, 500_000, 500_000]);
    expect(notSplitRemainder(split, figure(1_130_000, 160_000))).toBeNull();
    expect(notSplitRemainder(split, split.total)).toBeNull();
  });
  it("is nothing where the split is ahead of the figure, or either is missing", () => {
    expect(notSplitRemainder(split, figure(1_000_000, 100_000))).toBeNull();
    expect(notSplitRemainder(split, null)).toBeNull();
    expect(notSplitRemainder(null, figure(1000, 10))).toBeNull();
  });
});

describe("ModuleHostSplitReader", () => {
  it("reads at most once a minute and keeps the last answer when a read fails", async () => {
    let now = 0;
    let calls = 0;
    let fail = false;
    const reader = new ModuleHostSplitReader(async () => {
      calls++;
      if (fail) throw new ApiError(500, "Internal");
      return ANSWER;
    }, () => now);
    expect((await reader.refresh())?.hosts).toHaveLength(2);
    now += SPLIT_READ_MS - 1;
    await reader.refresh();
    expect(calls).toBe(1);
    now += 1;
    fail = true;
    expect((await reader.refresh())?.hosts).toHaveLength(2);
    expect(calls).toBe(2);
  });
  it("keeps the figure read with the split, not a newer one, until the next read", async () => {
    let now = 0;
    const reader = new ModuleHostSplitReader(async () => ANSWER, () => now);
    const first = figure(925_000, 20_000);
    await reader.refresh(first);
    expect(reader.base).toBe(first);
    // A burst within the minute: the figure moves, the split and its base do not.
    await reader.refresh(figure(9_000_000, 300_000));
    expect(reader.base).toBe(first);
    expect(notSplitRemainder(reader.split, reader.base)).toBeNull();
    now += SPLIT_READ_MS;
    const later = figure(9_000_000, 300_000);
    await reader.refresh(later);
    expect(reader.base).toBe(later);
  });
  it("reads again sooner when the figure has grown more than 5% past the one read with the split", async () => {
    let now = 0;
    let calls = 0;
    const reader = new ModuleHostSplitReader(async () => {
      calls++;
      return ANSWER;
    }, () => now);
    await reader.refresh(figure(1_000_000, 100_000));
    // 5% more: the minute holds.
    now += SPLIT_REREAD_MIN_MS;
    await reader.refresh(figure(1_050_000, 105_000));
    expect(calls).toBe(1);
    // 100x more, from a host the split does not hold: not before 15 s ...
    now = SPLIT_REREAD_MIN_MS - 1;
    await reader.refresh(figure(100_000_000, 10_000_000));
    expect(calls).toBe(1);
    // ... and from then on, at most every 15 s while it keeps growing.
    now = SPLIT_REREAD_MIN_MS;
    const burst = figure(100_000_000, 10_000_000);
    await reader.refresh(burst);
    expect(calls).toBe(2);
    expect(reader.base).toBe(burst);
    now += SPLIT_REREAD_MIN_MS - 1;
    await reader.refresh(figure(200_000_000, 20_000_000));
    expect(calls).toBe(2);
    now += 1;
    await reader.refresh(figure(200_000_000, 20_000_000));
    expect(calls).toBe(3);
  });
  it("backs off a failing read after a burst: 15 s, 30 s, 60 s, then once a minute", async () => {
    let now = 0;
    let fail = false;
    const at: number[] = [];
    const reader = new ModuleHostSplitReader(async () => {
      at.push(now);
      if (fail) throw new ApiError(500, "Internal");
      return ANSWER;
    }, () => now);
    await reader.refresh(figure(1_000_000, 100_000));
    // A burst, and the page fails from here: polled every 5 s for 4 minutes, the figure still growing.
    fail = true;
    for (now = 5_000; now <= 4 * 60_000; now += 5_000) await reader.refresh(figure(100_000_000 + now, 10_000_000));
    expect(at).toEqual([0, 15_000, 45_000, 105_000, 165_000, 225_000]);
    // A good read again: the sooner read is back at 15 s.
    fail = false;
    now = 285_000;
    await reader.refresh(figure(200_000_000, 20_000_000));
    expect(at.at(-1)).toBe(285_000);
    now += SPLIT_REREAD_MIN_MS;
    await reader.refresh(figure(400_000_000, 40_000_000));
    expect(at.at(-1)).toBe(285_000 + SPLIT_REREAD_MIN_MS);
  });
  it("after a restart (the figure shrank) drops the split at once and names no host until it is read again", async () => {
    let now = 0;
    let fail = false;
    let calls = 0;
    const reader = new ModuleHostSplitReader(async () => {
      calls++;
      if (fail) throw new ApiError(500, "Internal");
      return ANSWER;
    }, () => now);
    await reader.refresh(figure(1_080_000, 155_000));
    expect(mostlyOf(reader.split, reader.base)).not.toBeNull();
    // The web server started over 5 s later: the counters are smaller than the split's base.
    now = 5_000;
    fail = true;
    const restarted = figure(2_000, 1_900);
    const pending = reader.refresh(restarted);
    // Dropped before the read answers, and read at once, within the minute.
    expect(reader.split).toBeNull();
    expect(mostlyOf(reader.split, restarted)).toBeNull();
    await pending;
    expect(calls).toBe(2);
    // The read failed: still no split, so no host named.
    expect(reader.split).toBeNull();
    expect(reader.base).toBeNull();
    // The next good read names it again.
    fail = false;
    now += SPLIT_READ_MS;
    await reader.refresh(figure(1_000_000, 100_000));
    expect(mostlyOf(reader.split, figure(1_000_000, 100_000))?.host).toBe("demo.example.test");
  });
  it("a slow read from before a restart that answers after the new one does not bring the old split back", async () => {
    let now = 0;
    const answers: Array<(a: SavingsByHostResponse) => void> = [];
    const reader = new ModuleHostSplitReader(() => new Promise<SavingsByHostResponse>((resolve) => answers.push(resolve)), () => now);
    const first = reader.refresh(figure(1_000_000, 100_000));
    answers[0](ANSWER);
    await first;
    // A minute later the next read starts with the figure before the restart, and is slow ...
    now = SPLIT_READ_MS;
    const before = figure(1_080_000, 155_000);
    const slow = reader.refresh(before);
    // ... while the web server starts over: the split is dropped and read again at once.
    now += 5_000;
    const restarted = figure(2_000, 1_900);
    const fresh = reader.refresh(restarted);
    expect(answers).toHaveLength(3);
    // The new read answers first, then the old one.
    const after: SavingsByHostResponse = { ...ANSWER };
    answers[2](after);
    await fresh;
    expect(reader.base).toBe(restarted);
    const kept = reader.split;
    answers[1](ANSWER);
    await slow;
    expect(reader.base).toBe(restarted);
    expect(reader.split).toBe(kept);
  });
  it("the top host's share is of the figure shown now, not of the one read with the split", async () => {
    let now = 0;
    const reader = new ModuleHostSplitReader(async () => ANSWER, () => now);
    const split = await reader.refresh(figure(1_080_000, 155_000));
    expect(mostlyOf(split, reader.base)).not.toBeNull();
    // A burst within the minute, from a host the split does not hold: the figure is 100x what the split was read with.
    now += 5_000;
    const shown = figure(108_000_000, 15_500_000);
    await reader.refresh(shown);
    expect(mostlyOf(reader.split, shown)).toBeNull();
  });
  it("an older module (404) or a page turned off is not asked again", async () => {
    for (const error of [new ApiError(404, "Not Found"), new UnavailableError(403, "Forbidden", "/savings_by_host")]) {
      let now = 0;
      let calls = 0;
      const reader = new ModuleHostSplitReader(async () => {
        calls++;
        throw error;
      }, () => now);
      expect(await reader.refresh()).toBeNull();
      now += 10 * SPLIT_READ_MS;
      expect(await reader.refresh()).toBeNull();
      expect(calls).toBe(1);
    }
  });
});

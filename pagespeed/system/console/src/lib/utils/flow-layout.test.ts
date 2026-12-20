// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.

import { describe, expect, it } from "vitest";
import { FLOW_FLOOR, FLOW_MARK, FLOW_UNIT, flowLayout, ribbonWidths, type FlowSpec } from "./flow-layout";

const sum = (xs: readonly number[]) => xs.reduce((s, x) => s + x, 0);

describe("ribbon widths: the share of the whole, with a floor", () => {
  it("are in proportion and sum to the whole", () => {
    const w = ribbonWidths([26_552, 18_558, 22_525, 1_574]);
    expect(sum(w)).toBeCloseTo(FLOW_UNIT, 9);
    expect(w[0] / w[1]).toBeCloseTo(26_552 / 18_558, 9);
    expect(w[3]).toBeGreaterThan(FLOW_FLOOR);
  });

  it("never draw a part above zero thinner than the floor, and still sum to the whole", () => {
    const w = ribbonWidths([1_000_000, 1, 0, 2]);
    expect(w[1]).toBe(FLOW_FLOOR);
    expect(w[3]).toBe(FLOW_FLOOR);
    expect(w[2]).toBe(0);
    expect(sum(w)).toBeCloseTo(FLOW_UNIT, 9);
  });

  it("take the floor's room from the larger parts in proportion", () => {
    const w = ribbonWidths([600, 300, 1], 90, 3);
    expect(w[2]).toBe(3);
    expect(w[0] / w[1]).toBeCloseTo(2, 9);
    expect(sum(w)).toBeCloseTo(90, 9);
  });

  it("floor a part that the floor of another pushes below it", () => {
    // 10.5 of 111.5 is 9.4 of 100 px; once the first part takes the floor of 9, it is 8.6.
    const w = ribbonWidths([1, 10.5, 100], 100, 9);
    expect(w.slice(0, 2)).toEqual([9, 9]);
    expect(sum(w)).toBeCloseTo(100, 9);
  });

  it("draw nothing for an empty whole, and split evenly when every part needs the floor", () => {
    expect(ribbonWidths([0, 0, Number.NaN, -3])).toEqual([0, 0, 0, 0]);
    expect(ribbonWidths([1, 1, 1], 6, 3)).toEqual([2, 2, 2]);
  });
});

/** Two outcomes through a middle column to one end: the shape of the HTML flow. */
const SPEC: FlowSpec = {
  streams: [
    { key: "a", value: 99_999 },
    { key: "b", value: 1 },
  ],
  cols: [
    { head: "Start", x: 0, w: 0.2 },
    { head: "Middle", x: 0.4, w: 0.2 },
    { head: "End", x: 0.8, w: 0.2 },
  ],
  nodes: [
    { id: "all", col: 0, lines: ["100,000"] },
    { id: "a", col: 1, lines: ["A", "99,999"] },
    { id: "b", col: 1, lines: ["B", "1"] },
    { id: "end", col: 2, lines: ["End", "100,000", "third line"] },
  ],
  links: [
    { from: "all", to: "a", streams: ["a"], cls: "part-1", title: "A" },
    { from: "all", to: "b", streams: ["b"], cls: "part-2", title: "B" },
    { from: "a", to: "end", streams: ["a"], cls: "part-1", title: "A" },
    { from: "b", to: "end", streams: ["b"], cls: "part-2", title: "B" },
  ],
};

describe("flow layout", () => {
  const layout = flowLayout(SPEC, 1000);
  const marks = (node: string, x?: number) => layout.marks.filter((m) => m.node === node && (x === undefined || m.x === x));

  it("gives every column's edges the whole, and a 1-in-100,000 part the floor", () => {
    expect(sum(marks("all").map((m) => m.h))).toBeCloseTo(FLOW_UNIT, 9);
    expect(sum(marks("end").map((m) => m.h))).toBeCloseTo(FLOW_UNIT, 9);
    expect(sum(layout.ribbons.filter((r) => r.from === "all").map((r) => r.width))).toBeCloseTo(FLOW_UNIT, 9);
    expect(layout.ribbons.find((r) => r.from === "all" && r.to === "b")?.width).toBe(FLOW_FLOOR);
  });

  it("draws a middle node's two edges the same height", () => {
    for (const node of ["a", "b"]) {
      const [left, right] = [marks(node, 400), marks(node, 600 - FLOW_MARK)];
      expect(sum(left.map((m) => m.h))).toBeCloseTo(sum(right.map((m) => m.h)), 9);
    }
  });

  it("keeps each label inside its column and clear of the marks", () => {
    for (const l of layout.labels) {
      const col = SPEC.cols[l.col];
      expect(l.minX).toBeGreaterThanOrEqual(col.x * 1000);
      expect(l.maxX).toBeLessThanOrEqual((col.x + col.w) * 1000);
      const own = layout.marks.filter((m) => m.node === l.node);
      for (const m of own) expect(m.x + FLOW_MARK <= l.x || m.x >= l.maxX).toBe(true);
    }
    // A node with no inflow sets its label against its mark, on the left.
    expect(layout.labels.find((l) => l.node === "all")?.align).toBe("end");
    expect(layout.labels.find((l) => l.node === "end")?.align).toBe("start");
  });

  it("makes a node tall enough for its label, so the label's size is not a value", () => {
    const b = layout.labels.find((l) => l.node === "b");
    expect(b?.lines).toEqual(["B", "1"]);
    expect(layout.height).toBeGreaterThan(FLOW_UNIT);
  });

  it("draws no ribbon and no mark for a part of zero", () => {
    const empty = flowLayout({ ...SPEC, streams: [{ key: "a", value: 5 }, { key: "b", value: 0 }] }, 1000);
    expect(empty.ribbons.map((r) => `${r.from}-${r.to}`)).toEqual(["all-a", "a-end"]);
    expect(empty.marks.filter((m) => m.node === "b")).toEqual([]);
    expect(empty.labels.map((l) => l.node)).toContain("b");
  });
});

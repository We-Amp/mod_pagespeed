// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.

import { describe, expect, it } from "vitest";
import { figureAttributes, ratioOf, type FigureRead } from "./figure";
import { formatShare } from "./format";

interface Counters {
  served: number;
  total: number;
}

const read = (data: Counters): FigureRead<Counters> => ({
  source: "module",
  window: "since the web server started 5 h ago",
  data,
});

describe("ratioOf", () => {
  it("takes the part and the whole from one read, with that read's window and source", () => {
    const r = ratioOf(read({ served: 206, total: 274 }), (d) => d.served, (d) => d.total, "CSS, JavaScript and image requests");
    expect(r).toMatchObject({ part: 206, whole: 274, source: "module", window: "since the web server started 5 h ago" });
    expect(r.percent).toBeCloseTo(75.18, 2);
    expect(formatShare(r.percent)).toBe("75%");
  });

  it("has no share without a whole, and never one above 100%", () => {
    expect(ratioOf(read({ served: 0, total: 0 }), (d) => d.served, (d) => d.total, "requests").percent).toBeNull();
    const over = ratioOf(read({ served: 12, total: 10 }), (d) => d.served, (d) => d.total, "requests");
    expect(over.part).toBe(10);
    expect(over.percent).toBe(100);
    const negative = ratioOf(read({ served: -4, total: Number.NaN }), (d) => d.served, (d) => d.total, "requests");
    expect(negative).toMatchObject({ part: 0, whole: 0, percent: null });
  });

  it("reads 0% or 100% only when exact", () => {
    expect(formatShare(ratioOf(read({ served: 999, total: 1000 }), (d) => d.served, (d) => d.total, "requests").percent)).toBe("over 99%");
    expect(formatShare(ratioOf(read({ served: 1, total: 1000 }), (d) => d.served, (d) => d.total, "requests").percent)).toBe("under 1%");
    expect(formatShare(ratioOf(read({ served: 1, total: 1000 }), (d) => d.served, (d) => d.total, "requests").percent, 1)).toBe("0.1%");
  });
});

describe("figureAttributes", () => {
  it("marks a share with its base, window and source", () => {
    const r = ratioOf(read({ served: 1, total: 4 }), (d) => d.served, (d) => d.total, "requests");
    expect(figureAttributes(r)).toEqual({
      "data-ratio": "25",
      "data-base": "requests",
      "data-window": "since the web server started 5 h ago",
      "data-source": "module",
    });
  });
});

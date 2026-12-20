// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.

/**
 * The geometry of a flow diagram (FlowDiagram.svelte): columns of nodes
 * joined by ribbons whose width is the share of the whole they carry.
 *
 * The whole is split once into streams (for the HTML cache page: the four
 * outcomes). Each stream gets a width (ribbonWidths: the widths sum to the
 * whole's width, and a part above zero is never thinner than the floor), and
 * a ribbon is as wide as the streams it carries. So every column's marks sum
 * to the same whole, and a node's marks on its two sides are the same height.
 *
 * Only a node's coloured edge (its mark) is to scale. Its label sits beside
 * the mark with no fill and no border, and a node is made tall enough for
 * its label, so the label's size says nothing about the count.
 */

/** The whole's width, in px. */
export const FLOW_UNIT = 240;
/** The thinnest ribbon of a part above zero, in px. */
export const FLOW_FLOOR = 3;
/** A mark's width, in px. */
export const FLOW_MARK = 8;
/** Space between a mark and its label, in px. */
export const FLOW_LABEL_GAP = 6;
/** One label line, in px (the label's CSS line height). */
export const FLOW_LINE = 17;
/** Space above and below a label inside its node, in px. */
export const FLOW_PAD = 4;
/** Space between two nodes of a column, in px. */
export const FLOW_NODE_GAP = 14;

export interface FlowColumn {
  head: string;
  /** Left edge and width, as fractions of the drawn width. */
  x: number;
  w: number;
}

export interface FlowStream {
  key: string;
  value: number;
}

export interface FlowNode {
  id: string;
  col: number;
  /** Label lines; the first is the node's name. */
  lines: readonly string[];
}

export interface FlowLink {
  from: string;
  to: string;
  /** The streams the ribbon carries. */
  streams: readonly string[];
  /** The slot class of the ribbon and its marks. */
  cls: string;
  /** Hover text of the ribbon. */
  title: string;
}

export interface FlowSpec {
  streams: readonly FlowStream[];
  cols: readonly FlowColumn[];
  nodes: readonly FlowNode[];
  links: readonly FlowLink[];
}

export interface FlowMark {
  node: string;
  x: number;
  y: number;
  h: number;
  cls: string;
}

export interface FlowRibbon {
  from: string;
  to: string;
  d: string;
  /** Its width, in px. */
  width: number;
  cls: string;
  title: string;
}

export interface FlowLabel {
  node: string;
  col: number;
  lines: readonly string[];
  /** Left edge, or right edge for a label set against its mark's left side. */
  x: number;
  y: number;
  align: "start" | "end";
  /** The span the label may take, in px: inside its column and clear of every mark. */
  minX: number;
  maxX: number;
}

export interface FlowHead {
  text: string;
  x: number;
  w: number;
}

export interface FlowLayout {
  width: number;
  /** The height of the body under the column heads; the heads take the room their text needs. */
  height: number;
  heads: FlowHead[];
  marks: FlowMark[];
  ribbons: FlowRibbon[];
  labels: FlowLabel[];
}

/**
 * The widths of the parts of a whole `unit` px wide: in proportion to their
 * values, a part above zero at least `floor` px, a part of zero none. The
 * widths sum to `unit` whenever any part is above zero; the room the floor
 * gives a small part is taken from the larger parts in proportion.
 */
export function ribbonWidths(values: readonly number[], unit: number = FLOW_UNIT, floor: number = FLOW_FLOOR): number[] {
  const v = values.map((x) => (Number.isFinite(x) && x > 0 ? x : 0));
  const out = v.map(() => 0);
  const live = v.map((x, i) => (x > 0 ? i : -1)).filter((i) => i >= 0);
  if (live.length === 0) return out;
  // A part the floor holds stays at the floor; the rest share what is left.
  // Raising one part can push another below the floor, so repeat until none moves.
  const floored = new Set<number>();
  if (floor * live.length >= unit) {
    for (const i of live) out[i] = unit / live.length;
    return out;
  }
  for (;;) {
    const free = live.filter((i) => !floored.has(i));
    const room = unit - floor * floored.size;
    const sum = free.reduce((s, i) => s + v[i], 0);
    let moved = false;
    for (const i of free) {
      const w = (v[i] / sum) * room;
      if (w < floor) {
        floored.add(i);
        moved = true;
      }
    }
    if (!moved) {
      for (const i of free) out[i] = (v[i] / sum) * room;
      for (const i of floored) out[i] = floor;
      return out;
    }
  }
}

interface Placed {
  node: FlowNode;
  ins: FlowLink[];
  outs: FlowLink[];
  inW: number;
  outW: number;
  x: number;
  w: number;
  y: number;
  h: number;
}

/** The layout of `spec` drawn `width` px wide. */
export function flowLayout(spec: FlowSpec, width: number): FlowLayout {
  const widths = ribbonWidths(spec.streams.map((s) => s.value));
  const streamW = new Map(spec.streams.map((s, i) => [s.key, widths[i]]));
  const linkW = (l: FlowLink) => l.streams.reduce((s, k) => s + (streamW.get(k) ?? 0), 0);

  const placed = new Map<string, Placed>();
  for (const node of spec.nodes) {
    const ins = spec.links.filter((l) => l.to === node.id);
    const outs = spec.links.filter((l) => l.from === node.id);
    const inW = ins.reduce((s, l) => s + linkW(l), 0);
    const outW = outs.reduce((s, l) => s + linkW(l), 0);
    const col = spec.cols[node.col];
    const h = Math.max(inW, outW, node.lines.length * FLOW_LINE + 2 * FLOW_PAD);
    placed.set(node.id, { node, ins, outs, inW, outW, x: col.x * width, w: col.w * width, y: 0, h });
  }

  // Each column's nodes stacked in order, the columns centred on the tallest.
  const columns = spec.cols.map((_, ci) => [...placed.values()].filter((p) => p.node.col === ci));
  const colH = columns.map((ps) => ps.reduce((s, p) => s + p.h, 0) + FLOW_NODE_GAP * Math.max(0, ps.length - 1));
  const body = Math.max(0, ...colH);
  columns.forEach((ps, ci) => {
    let y = (body - colH[ci]) / 2;
    for (const p of ps) {
      p.y = y;
      y += p.h + FLOW_NODE_GAP;
    }
  });

  // Where each ribbon leaves and arrives: stacked in link order, centred on the node.
  const y0 = new Map<FlowLink, number>();
  const y1 = new Map<FlowLink, number>();
  const marks: FlowMark[] = [];
  for (const p of placed.values()) {
    let yOut = p.y + (p.h - p.outW) / 2;
    for (const l of p.outs) {
      const w = linkW(l);
      y0.set(l, yOut);
      if (w > 0) marks.push({ node: p.node.id, x: p.x + p.w - FLOW_MARK, y: yOut, h: w, cls: l.cls });
      yOut += w;
    }
    let yIn = p.y + (p.h - p.inW) / 2;
    for (const l of p.ins) {
      const w = linkW(l);
      y1.set(l, yIn);
      if (w > 0) marks.push({ node: p.node.id, x: p.x, y: yIn, h: w, cls: l.cls });
      yIn += w;
    }
  }

  const ribbons: FlowRibbon[] = [];
  for (const l of spec.links) {
    const w = linkW(l);
    if (w <= 0) continue;
    const a = placed.get(l.from);
    const b = placed.get(l.to);
    if (a === undefined || b === undefined) continue;
    const xa = a.x + a.w;
    const xb = b.x;
    const m = (xa + xb) / 2;
    const ya = y0.get(l) ?? 0;
    const yb = y1.get(l) ?? 0;
    const r = (n: number) => Math.round(n * 100) / 100;
    ribbons.push({
      from: l.from,
      to: l.to,
      width: w,
      cls: l.cls,
      title: l.title,
      d:
        `M${r(xa)},${r(ya)}C${r(m)},${r(ya)} ${r(m)},${r(yb)} ${r(xb)},${r(yb)}` +
        `L${r(xb)},${r(yb + w)}C${r(m)},${r(yb + w)} ${r(m)},${r(ya + w)} ${r(xa)},${r(ya + w)}Z`,
    });
  }

  const labels: FlowLabel[] = [];
  for (const p of placed.values()) {
    const y = p.y + (p.h - p.node.lines.length * FLOW_LINE) / 2;
    const inEdge = p.ins.length > 0 ? p.x + FLOW_MARK + FLOW_LABEL_GAP : p.x;
    const outEdge = p.outs.length > 0 ? p.x + p.w - FLOW_MARK - FLOW_LABEL_GAP : p.x + p.w;
    // A node with no inflow sets its label against its own mark, on the left of it.
    const end = p.ins.length === 0 && p.outs.length > 0;
    labels.push({
      node: p.node.id,
      col: p.node.col,
      lines: p.node.lines,
      x: end ? outEdge : inEdge,
      y,
      align: end ? "end" : "start",
      minX: p.x,
      maxX: outEdge,
    });
  }

  const heads = spec.cols.map((c) => ({ text: c.head, x: c.x * width, w: c.w * width }));
  return { width, height: body + 2, heads, marks, ribbons, labels };
}

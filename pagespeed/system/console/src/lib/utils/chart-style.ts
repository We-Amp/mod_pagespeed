// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.

// How a chart's series are drawn. Colour is never the only channel: in a
// chart with several series each one also has its own dash pattern, so the
// series stay apart in grey print, for colour-blind readers and under forced
// colours, where every series takes the one highlight colour.

/** The series colours as theme-token names, in drawing order. */
export const SERIES_TOKENS = ["--ps-chart-1", "--ps-chart-2", "--ps-chart-3", "--ps-chart-4"] as const;

/** One dash pattern per series, in CSS pixels (dash, gap, ...); the first is solid. */
export const SERIES_DASHES: ReadonlyArray<readonly number[]> = [[], [6, 4], [2, 3], [10, 3, 2, 3]];

/** The line width, in CSS pixels. */
export const LINE_WIDTH = 1.5;

/** The opacity of the area under a single series. */
export const AREA_OPACITY = 0.08;

/** The colours a chart is drawn with, resolved from the page. */
export interface ChartColours {
  /** Axis labels. */
  text: string;
  /** Grid lines and ticks: fainter than the data. */
  grid: string;
  /** The axis line along the plot's edges. */
  axis: string;
  /** One colour per series slot (`SERIES_TOKENS`), or one colour for every series. */
  series: readonly string[];
  /** True under forced colours: no translucent fill, system colours only. */
  forced: boolean;
}

export interface SeriesStyle {
  stroke: string;
  /** CSS pixels. */
  width: number;
  /** CSS pixels; empty for a solid line. */
  dash: number[];
  /** The area under the line; absent when the series has no fill. */
  fill?: string;
}

/** The token name of the colour for series `index`. */
export function seriesToken(index: number): string {
  return SERIES_TOKENS[index % SERIES_TOKENS.length];
}

/**
 * The dash pattern of series `index` in a chart of `count` series: solid when
 * the chart has one series, otherwise one pattern per series.
 */
export function seriesDash(index: number, count: number): number[] {
  if (count <= 1) return [];
  return [...SERIES_DASHES[index % SERIES_DASHES.length]];
}

/** The same pattern as an SVG `stroke-dasharray` ("none" for solid). */
export function dashArray(index: number, count: number): string {
  const dash = seriesDash(index, count);
  return dash.length === 0 ? "none" : dash.join(" ");
}

/**
 * A colour at an opacity, for a canvas fill: "#rrggbb" in (the chart tokens
 * are pinned to that form), "rgba(r, g, b, a)" out; null for any other form.
 */
export function withOpacity(colour: string, opacity: number): string | null {
  const hex = /^#([0-9a-f]{6})$/i.exec(colour.trim());
  if (hex === null) return null;
  const n = parseInt(hex[1], 16);
  return `rgba(${(n >> 16) & 255}, ${(n >> 8) & 255}, ${n & 255}, ${opacity})`;
}

/**
 * A colour without its transparency: "rgba(r, g, b, a)" in, "rgb(r, g, b)"
 * out; any other form unchanged. A system colour can come back translucent,
 * and a thin line drawn translucent fades into the background.
 */
export function opaque(colour: string): string {
  const fn = /^rgba\(\s*(\d+)[,\s]+(\d+)[,\s]+(\d+)\s*[,/]\s*[\d.]+%?\s*\)$/i.exec(colour.trim());
  return fn === null ? colour : `rgb(${fn[1]}, ${fn[2]}, ${fn[3]})`;
}

/**
 * How series `index` of `count` is drawn. A single series gets a light area
 * fill under its line; several series get a dash pattern each and no fill,
 * so the areas do not cover each other. Under forced colours nothing is
 * filled: a translucent system colour is not the user's palette.
 */
export function seriesStyle(index: number, count: number, colours: ChartColours): SeriesStyle {
  const stroke = colours.series[index % colours.series.length];
  const style: SeriesStyle = { stroke, width: LINE_WIDTH, dash: seriesDash(index, count) };
  if (count === 1 && !colours.forced) {
    const fill = withOpacity(stroke, AREA_OPACITY);
    if (fill !== null) style.fill = fill;
  }
  return style;
}

/**
 * What a chart's value axis shows: "zero" for counters, rates, bytes and
 * counts (the axis starts at 0, so a line's height is its size); "percent"
 * for a share (0 to 100, or a floor that still shows at least 10 points).
 */
export type YScale = "zero" | "percent";

/** The least number of labelled values on a value axis. */
export const MIN_Y_TICKS = 3;

/**
 * The value axis's range for data from `dataMin` to `dataMax` (null when
 * nothing is drawn). "zero": 0 to the data maximum plus a tenth, at least one
 * unit, reaching below 0 (by a tenth more) only when a value does. "percent": 0 to 100, or, when every value lies at 60 or above, from
 * the tens below the lowest value (at most 90) to 100.
 */
export function yRange(dataMin: number | null, dataMax: number | null, scale: YScale): [number, number] {
  if (scale === "percent") {
    if (dataMin === null || !Number.isFinite(dataMin) || dataMin < 60) return [0, 100];
    return [Math.min(90, Math.floor(dataMin / 10) * 10), 100];
  }
  const max = dataMax === null || !Number.isFinite(dataMax) ? 0 : dataMax;
  const min = dataMin !== null && Number.isFinite(dataMin) && dataMin < 0 ? dataMin * 1.1 : 0;
  return [min, Math.max(1, max * 1.1)];
}

/**
 * The values to label on a value axis from `min` to `max`: round steps
 * (1, 2 or 5 times a power of ten) taken so the axis has at least
 * MIN_Y_TICKS labels and at most six.
 */
export function ySplits(min: number, max: number): number[] {
  if (!Number.isFinite(min) || !Number.isFinite(max) || max <= min) return [min];
  const span = max - min;
  const raw = span / (MIN_Y_TICKS + 1);
  const pow = Math.pow(10, Math.floor(Math.log10(raw)));
  let step = pow;
  for (const m of [1, 2, 5, 10]) {
    if (span / (pow * m) <= 5) {
      step = pow * m;
      break;
    }
  }
  // Too coarse a step for three labels: take the next smaller round step.
  while (Math.floor(max / step) - Math.ceil(min / step) + 1 < MIN_Y_TICKS) step /= 2;
  const out: number[] = [];
  for (let v = Math.ceil(min / step) * step; v <= max + step * 1e-9; v += step) out.push(Number(v.toPrecision(12)));
  return out;
}

/**
 * Which side of its line a marker's label goes: "right" when the label
 * (`labelWidth` wide, `pad` from the line) fits before the plot's right edge
 * (`plotRight`), else "left", so a label near the edge stays inside the plot.
 */
export function markerLabelSide(x: number, labelWidth: number, plotRight: number, pad: number): "left" | "right" {
  return labelWidth <= plotRight - (x + pad) ? "right" : "left";
}

/**
 * Marker positions (sorted, in px) drawn as groups: a marker within `gapPx`
 * of the group's first joins it. Each group is drawn once, at its first
 * marker, with how many it holds.
 */
export function markerGroups(xs: readonly number[], gapPx: number): { x: number; count: number }[] {
  const out: { x: number; count: number }[] = [];
  for (const x of xs) {
    const last = out[out.length - 1];
    if (last !== undefined && x - last.x < gapPx) last.count++;
    else out.push({ x, count: 1 });
  }
  return out;
}

/** A restart marker's label as drawn: at `x`, holding `count` restarts, on one `side` of its line, from `from` to `to` (px). */
export interface MarkerLabel {
  x: number;
  count: number;
  side: "left" | "right";
  from: number;
  to: number;
}

/**
 * The restart labels to draw, none over another: markerGroups first, then
 * any two neighbouring groups whose labels (`widthOf(count)` wide, `pad`
 * from their line, on the side markerLabelSide gives) would touch become one
 * group, at the first one's place, with both counts. Repeated until no two
 * labels touch.
 */
export function markerLabels(xs: readonly number[], gapPx: number, widthOf: (count: number) => number, plotRight: number, pad: number): MarkerLabel[] {
  let groups = markerGroups(xs, gapPx);
  for (;;) {
    const placed = groups.map((g): MarkerLabel => {
      const w = widthOf(g.count);
      const side = markerLabelSide(g.x, w, plotRight, pad);
      const from = side === "right" ? g.x + pad : g.x - pad - w;
      return { x: g.x, count: g.count, side, from, to: from + w };
    });
    const i = placed.findIndex((p, k) => k > 0 && p.from < placed[k - 1].to + pad);
    if (i < 0) return placed;
    groups = [...groups.slice(0, i - 1), { x: groups[i - 1].x, count: groups[i - 1].count + groups[i].count }, ...groups.slice(i + 1)];
  }
}

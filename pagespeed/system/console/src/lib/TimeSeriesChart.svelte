<!--
  SPDX-License-Identifier: Apache-2.0
  Copyright (c) 2024-2026 We-Amp B.V.
-->

<script lang="ts">
  // A time-series line chart on uPlot, themed from the console's CSS tokens.
  // The canvas does not follow CSS by itself, so the chart is drawn again
  // with fresh colours when the colour scheme or forced colours change;
  // under forced colours it uses the user's system colours. A visually hidden
  // paragraph summarises the series and names the chart (aria-labelledby),
  // so the text alternative is announced once and is also there to copy.
  import { onDestroy, onMount } from "svelte";
  import uPlot from "uplot";
  import "uplot/dist/uPlot.min.css";
  import {
    alignedData,
    axisFont,
    DAY_SECONDS,
    seriesSummary,
    splitUnit,
    timeTickLabels,
    valueAxisWidth,
    type ChartSeries,
    type TickFormatter,
  } from "./utils/chart-summary";
  import { markerLabels, opaque, SERIES_TOKENS, seriesStyle, yRange, ySplits, type ChartColours, type YScale } from "./utils/chart-style";

  interface Props {
    title: string;
    /** Epoch seconds, oldest first. */
    timestamps: number[];
    series: ChartSeries[];
    /** The plot's height, or its least height when `aspect` is set. */
    height?: number;
    /** Width over height: the plot grows with its width, from `height` up to `maxHeight`. */
    aspect?: number;
    maxHeight?: number;
    showLegend?: boolean;
    /** Formats the latest values in the text summary (e.g. formatRate). */
    formatValue?: (v: number) => string;
    /** The value axis's unit, printed once above the axis (e.g. "per second"). */
    unit?: string;
    /** The y-axis labels for the axis's splits (e.g. bytesRateTicks); a unit they share is printed once instead. */
    tickValues?: TickFormatter;
    /** "zero": the value axis starts at 0; "percent": 0 to 100, or a floor that shows at least 10 points. */
    scale?: YScale;
    /** Web server restarts inside the drawn span (epoch seconds): a dotted vertical line each, named "restart or reload": the counters do not tell the two apart. */
    markers?: readonly number[];
    /**
     * A dashed horizontal reference line, named on the line (e.g. "average
     * 91.7%"); with `inHead`, the card's head names it and the line carries
     * no text, so no label sits on the data.
     */
    reference?: { value: number; label: string; inHead?: boolean } | null;
    /** Mark the newest value with a dot and its figure (formatted with `formatValue`). */
    latestDot?: boolean;
    /** The newest figure as the card's head words it, for the text alternative (default: the newest value). */
    latestText?: string;
  }

  let { title, timestamps, series, height = 200, aspect, maxHeight, showLegend, formatValue, unit = "", tickValues, scale = "zero", markers = [], reference = null, latestDot = false, latestText }: Props = $props();
  const uid = $props.id();
  const summaryId = `ts-chart-${uid}`;

  let container: HTMLDivElement;
  let chart: uPlot | null = null;

  /** The plot's height for a width: fixed, or following the width within bounds. */
  function heightFor(width: number): number {
    if (aspect === undefined || width <= 0) return height;
    return Math.round(Math.min(maxHeight ?? height, Math.max(height, width / aspect)));
  }
  // The measured height once the chart knows its width; until then, `height`.
  let plotHeight = $state(0);
  let shownHeight = $derived(plotHeight > 0 ? plotHeight : height);
  let observer: ResizeObserver | null = null;
  /** The unit the value axis's labels share, printed once above the plot. */
  let tickUnit = $state("");
  let axisUnit = $derived(unit !== "" ? unit : tickUnit);
  /** The text alternative: the latest figure, the average and the restarts drawn, not only the line. */
  let summary = $derived.by(() => {
    const first = timestamps[0] ?? 0;
    const last = timestamps[timestamps.length - 1] ?? 0;
    return seriesSummary(title, series, formatValue, {
      latest: latestText,
      average: reference === null ? null : reference.value,
      restarts: markers.filter((t) => t >= first && t <= last),
      spanSec: last - first,
    });
  });

  function cssVar(name: string, fallback: string): string {
    const value = getComputedStyle(container).getPropertyValue(name).trim();
    return value === "" ? fallback : value;
  }

  const FORCED = "(forced-colors: active)";
  const DARK = "(prefers-color-scheme: dark)";

  /** A system colour (CanvasText, Highlight, ...) as the browser paints it now, opaque. */
  function systemColour(keyword: string): string {
    const probe = document.createElement("span");
    probe.style.cssText = `position:absolute;visibility:hidden;forced-color-adjust:none;color:${keyword}`;
    document.body.append(probe);
    const value = getComputedStyle(probe).color;
    probe.remove();
    return value === "" ? keyword : opaque(value);
  }

  /** The colours to draw with: the theme's tokens, or the forced palette's system colours. */
  function chartColours(): ChartColours {
    if (matchMedia(FORCED).matches) {
      const text = systemColour("CanvasText");
      return { text, grid: systemColour("GrayText"), axis: text, series: [systemColour("Highlight")], forced: true };
    }
    return {
      text: cssVar("--ps-text-secondary", "CanvasText"),
      grid: cssVar("--ps-chart-grid", "GrayText"),
      axis: cssVar("--ps-border", "GrayText"),
      series: SERIES_TOKENS.map((token) => cssVar(token, "CanvasText")),
      forced: false,
    };
  }

  function axisValue(v: number): string {
    const abs = Math.abs(v);
    if (abs >= 1e9) return `${(v / 1e9).toFixed(1)}G`;
    if (abs >= 1e6) return `${(v / 1e6).toFixed(1)}M`;
    if (abs >= 1e3) return `${(v / 1e3).toFixed(1)}k`;
    return String(Math.round(v * 100) / 100);
  }

  /** Restart markers closer than this (CSS px) are drawn as one, with a count. */
  const MARKER_GAP_PX = 48;
  /** The room above the plot the restart labels take, when there are restarts in the data's span (CSS px). */
  const MARKER_LABEL_ROOM_PX = 16;

  // uPlot's default value-axis width; an axis never gets narrower than this.
  const MIN_VALUE_AXIS = 50;

  // The value axis reserves room for its widest label, so a label such as
  // "1.50 KB/s" is shown in full instead of losing its number on the left.
  // uPlot keeps the axis font in device pixels; measured widths are divided
  // back to CSS pixels. After the first passes the size is kept so the
  // layout settles.
  function valueAxisSize(self: uPlot, values: string[] | null, axisIdx: number, cycleNum: number): number {
    const axis = self.axes[axisIdx] as uPlot.Axis & { _size?: number };
    if (cycleNum > 1 && typeof axis._size === "number") return axis._size;
    const font = axis.font as unknown as [string, number] | string | undefined;
    const ratio = uPlot.pxRatio || 1;
    const ctx = self.ctx;
    if (font !== undefined) ctx.font = Array.isArray(font) ? font[0] : font;
    const extra = (axis.ticks?.show === false ? 0 : (axis.ticks?.size ?? 10)) + (axis.gap ?? 5);
    return valueAxisWidth(values, (label) => ctx.measureText(label).width / ratio, extra, MIN_VALUE_AXIS);
  }

  function buildOptions(width: number, plot: number): uPlot.Options {
    const colours = chartColours();
    const text = colours.text;
    // Forced colours have no "fainter" shade: GrayText can be as bright as the
    // data in a dark palette, so the grid is dotted to stay behind the series.
    // uPlot scales line widths to device pixels, but not dash patterns.
    const ratio = window.devicePixelRatio || 1;
    const grid = { stroke: colours.grid, width: 1, ...(colours.forced ? { dash: [ratio, 3 * ratio] } : {}) };
    container.dataset.gridDash = JSON.stringify(grid.dash ?? []);
    const ticks = { stroke: colours.grid, width: 1 };
    const border = { show: true, stroke: colours.axis, width: 1 };
    container.dataset.dashRatio = String(ratio);
    // Axis labels in the body face, as the rest of the card's text.
    const font = axisFont(cssVar("--ps-font-family", "sans-serif"));
    // Room above the plot for the restart labels, only where a restart falls in the data's span.
    const first = timestamps[0] ?? 0;
    const last = timestamps[timestamps.length - 1] ?? 0;
    const labelRoom = markers.some((t) => t >= first && t <= last) ? MARKER_LABEL_ROOM_PX : null;
    return {
      width,
      height: plot,
      ...(labelRoom === null ? {} : { padding: [labelRoom, null, null, null] as uPlot.Padding }),
      legend: { show: showLegend ?? series.length > 1 },
      cursor: { show: true },
      scales: {
        x: { time: true },
        y: { range: (_u, min, max) => yRange(min, max, scale) },
      },
      axes: [
        {
          stroke: text,
          font,
          grid,
          ticks,
          border,
          // Room for an hh:mm:ss label between ticks, or a dated one on an
          // axis over more than a day; the step between ticks decides
          // whether seconds are shown.
          space: (_u, _axis, min, max) => (max - min > DAY_SECONDS ? 110 : 80),
          values: (u, splits) => {
            const labels = timeTickLabels(splits, undefined, (u.scales.x.max ?? 0) - (u.scales.x.min ?? 0));
            container.dataset.timeLabels = JSON.stringify(labels);
            return labels;
          },
        },
        {
          stroke: text,
          font,
          grid,
          ticks,
          border,
          size: valueAxisSize,
          splits: (self) => (tickValues?.splits ?? ySplits)(self.scales.y.min ?? 0, self.scales.y.max ?? 1),
          values: (self, splits) => {
            const formatted = tickValues ? tickValues(splits) : splits.map((v) => (v === null ? "" : axisValue(v)));
            const split = splitUnit(formatted);
            tickUnit = split.unit;
            const labels = split.labels;
            // The labels as drawn (the formatter's own output, nothing else),
            // so the axis width can be checked against them.
            container.dataset.valueLabels = JSON.stringify(labels);
            container.dataset.yMin = String(self.scales.y.min ?? "");
            return labels;
          },
        },
      ],
      hooks: { draw: [drawMarkers] },
      series: [
        {},
        ...series.map((s, i) => {
          const style = seriesStyle(i, series.length, colours);
          return {
            label: s.label,
            stroke: style.stroke,
            width: style.width,
            dash: style.dash.map((d) => d * ratio),
            // No area under a line whose axis does not start at zero: its height would mean nothing.
            ...(style.fill === undefined
              ? {}
              : { fill: (u: uPlot) => ((u.scales.y.min ?? 0) > 0 ? "transparent" : (style.fill as string)) }),
            // Markers only where samples lie at least 14 px apart (as with
            // the former 2 px line): a lone sample shows, a dense tail does not.
            points: { space: 14 },
            spanGaps: false,
          };
        }),
      ],
    };
  }

  /** Text on the plot with a halo in the card's colour, so a line under it does not cross it. */
  function haloText(ctx: CanvasRenderingContext2D, text: string, x: number, y: number, colour: string, halo: string): void {
    ctx.lineWidth = 3 * (uPlot.pxRatio || 1);
    ctx.strokeStyle = halo;
    ctx.setLineDash([]);
    ctx.strokeText(text, x, y);
    ctx.fillStyle = colour;
    ctx.fillText(text, x, y);
  }

  /**
   * Drawn over the series: a dotted vertical line named "restart" at each
   * restart in the span, the dashed reference line named on the line, and
   * the newest value as a dot with its figure.
   */
  function drawMarkers(self: uPlot): void {
    const min = self.scales.x.min;
    const max = self.scales.x.max;
    let drawn = 0;
    // Each marker's line break, checked on the first sample at or after it.
    let checked = 0;
    let gapsAtRestarts = true;
    const colours = chartColours();
    const halo = colours.forced ? systemColour("Canvas") : cssVar("--ps-surface", "Canvas");
    const ctx = self.ctx;
    const ratio = uPlot.pxRatio || 1;
    const { left, top, width: w, height: h } = self.bbox;
    ctx.save();
    ctx.font = axisFont(cssVar("--ps-font-family", "sans-serif"), 11 * ratio);
    const labels: string[] = [];
    const sides: string[] = [];
    // Each label's extent along the time axis (CSS px), in the same order.
    const boxes: Array<[number, number]> = [];
    if (min !== undefined && max !== undefined) {
      const inSpan = markers.filter((t) => t >= min && t <= max).sort((a, b) => a - b);
      ctx.strokeStyle = colours.text;
      ctx.lineWidth = ratio;
      ctx.setLineDash([2 * ratio, 3 * ratio]);
      for (const t of inSpan) {
        const x = Math.round(self.valToPos(t, "x", true));
        ctx.beginPath();
        ctx.moveTo(x, top);
        ctx.lineTo(x, top + h);
        ctx.stroke();
      }
      // The labels go above the plot, in the room the chart keeps there
      // (MARKER_LABEL_ROOM_PX), so none is drawn over a line. Restarts
      // close together, or whose labels would touch, are one label with a
      // count, so labels never print over each other.
      const label = (count: number) => (count === 1 ? "restart or reload" : `${count} restarts or reloads`);
      const placed = markerLabels(
        inSpan.map((t) => self.valToPos(t, "x", true) / ratio),
        MARKER_GAP_PX,
        (count) => ctx.measureText(label(count)).width / ratio,
        (left + w) / ratio,
        3,
      );
      ctx.textBaseline = "bottom";
      for (const g of placed) {
        labels.push(label(g.count));
        sides.push(g.side);
        boxes.push([Math.round(g.from), Math.round(g.to)]);
        ctx.textAlign = g.side === "right" ? "left" : "right";
        const x = Math.round(g.x * ratio);
        haloText(ctx, label(g.count), g.side === "right" ? x + 3 * ratio : x - 3 * ratio, top - 2 * ratio, colours.text, halo);
      }
      for (const t of inSpan) {
        // The line breaks at a restart: the first sample at or after it has no value.
        const i = timestamps.findIndex((ts) => ts >= t);
        if (i >= 0) {
          checked++;
          const v = series[0]?.data[i];
          if (v !== null && v !== undefined) gapsAtRestarts = false;
        }
        drawn++;
      }
    }
    container.dataset.markerLabels = JSON.stringify(labels);
    // The side of its line each label is drawn on, in the same order.
    container.dataset.markerSides = JSON.stringify(sides);
    container.dataset.markerBoxes = JSON.stringify(boxes);
    if (reference !== null && Number.isFinite(reference.value)) {
      const y = Math.round(self.valToPos(reference.value, "y", true));
      const refColour = colours.forced ? colours.text : cssVar("--ps-chart-ref", colours.text);
      ctx.strokeStyle = refColour;
      ctx.lineWidth = ratio;
      ctx.setLineDash([6 * ratio, 4 * ratio]);
      ctx.beginPath();
      ctx.moveTo(left, y);
      ctx.lineTo(left + w, y);
      ctx.stroke();
      if (reference.inHead !== true) {
        ctx.textAlign = "left";
        ctx.textBaseline = "bottom";
        haloText(ctx, reference.label, left + 4 * ratio, y - 2 * ratio, refColour, halo);
      }
    }
    container.dataset.reference = reference === null ? "" : reference.label;
    container.dataset.referenceOnLine = String(reference !== null && reference.inHead !== true);
    // Set again below only when a dot is drawn: a figure from an earlier draw never stays.
    delete container.dataset.latestDot;
    if (latestDot && series.length > 0) {
      const data = series[0].data;
      let i = data.length - 1;
      while (i >= 0 && (data[i] === null || !Number.isFinite(data[i] as number))) i--;
      if (i >= 0) {
        const v = data[i] as number;
        const x = self.valToPos(timestamps[i], "x", true);
        const y = self.valToPos(v, "y", true);
        const stroke = colours.series[0];
        ctx.setLineDash([]);
        ctx.fillStyle = stroke;
        ctx.beginPath();
        ctx.arc(x, y, 3.5 * ratio, 0, 2 * Math.PI);
        ctx.fill();
        ctx.textAlign = "right";
        ctx.textBaseline = "bottom";
        const label = formatValue ? formatValue(v) : axisValue(v);
        haloText(ctx, label, x - 5 * ratio, y - 4 * ratio, colours.text, halo);
        container.dataset.latestDot = label;
      }
    }
    ctx.restore();
    container.dataset.markers = String(drawn);
    container.dataset.gapAtRestart = String(drawn > 0 && checked === drawn && gapsAtRestarts);
  }

  function draw(): void {
    chart?.destroy();
    plotHeight = heightFor(container.clientWidth);
    chart = new uPlot(buildOptions(container.clientWidth, plotHeight), alignedData(timestamps, series), container);
  }

  // A change of colour scheme or of forced colours draws the chart again.
  const schemeQueries: MediaQueryList[] = [];
  function onSchemeChange(): void {
    if (chart !== null) draw();
  }

  // A browser zoom or a move to another screen changes the device pixel
  // ratio, which the dash lengths were computed from: draw again, and watch
  // for the next change (a resolution query matches one ratio only).
  let ratioQuery: MediaQueryList | null = null;
  function watchPixelRatio(): void {
    ratioQuery?.removeEventListener("change", onRatioChange);
    ratioQuery = matchMedia(`(resolution: ${window.devicePixelRatio || 1}dppx)`);
    ratioQuery.addEventListener("change", onRatioChange);
  }
  function onRatioChange(): void {
    watchPixelRatio();
    if (chart !== null) draw();
  }

  onMount(() => {
    draw();
    watchPixelRatio();
    for (const query of [DARK, FORCED]) {
      const list = matchMedia(query);
      list.addEventListener("change", onSchemeChange);
      schemeQueries.push(list);
    }
    observer = new ResizeObserver((entries) => {
      const width = entries[0]?.contentRect.width ?? 0;
      if (chart === null || width <= 0) return;
      plotHeight = heightFor(width);
      chart.setSize({ width, height: plotHeight });
    });
    observer.observe(container);
  });

  // Data updates come from the page's poll; setData redraws in place.
  $effect(() => {
    chart?.setData(alignedData(timestamps, series));
  });

  onDestroy(() => {
    for (const list of schemeQueries) list.removeEventListener("change", onSchemeChange);
    ratioQuery?.removeEventListener("change", onRatioChange);
    observer?.disconnect();
    chart?.destroy();
    chart = null;
  });
</script>

{#if axisUnit !== ""}<p class="ts-unit" aria-hidden="true" data-testid="chart-unit">{axisUnit}</p>{/if}
<div class="ts-chart" bind:this={container} role="img" aria-labelledby={summaryId} style:height="{shownHeight}px"></div>
<p class="visually-hidden chart-summary-text" id={summaryId}>{summary}</p>

<style>
  .ts-chart {
    width: 100%;
  }

  .ts-unit {
    margin: 0 0 var(--ps-space-xs);
    font-size: var(--ps-font-size-xs);
    color: var(--ps-text-secondary);
  }

  .ts-chart :global(.u-over),
  .ts-chart :global(.u-under) {
    /* keep uPlot's canvases inside the card's rounded corners */
    border-radius: var(--ps-border-radius);
  }
</style>

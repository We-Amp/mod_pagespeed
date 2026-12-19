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
    seriesSummary,
    splitUnit,
    timeTickLabels,
    valueAxisWidth,
    type ChartSeries,
  } from "./utils/chart-summary";
  import { opaque, SERIES_TOKENS, seriesStyle, yRange, ySplits, type ChartColours, type YScale } from "./utils/chart-style";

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
    tickValues?: (splits: ReadonlyArray<number | null>) => string[];
    /** "zero": the value axis starts at 0; "percent": 0 to 100, or a floor that shows at least 10 points. */
    scale?: YScale;
    /** Web server restarts inside the drawn span (epoch seconds): a dotted vertical line each. */
    markers?: readonly number[];
  }

  let { title, timestamps, series, height = 200, aspect, maxHeight, showLegend, formatValue, unit = "", tickValues, scale = "zero", markers = [] }: Props = $props();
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
    return {
      width,
      height: plot,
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
          // Room for an hh:mm:ss label between ticks; the step between
          // ticks decides whether seconds are shown.
          space: 80,
          values: (_u, splits) => timeTickLabels(splits),
        },
        {
          stroke: text,
          font,
          grid,
          ticks,
          border,
          size: valueAxisSize,
          splits: (self) => ySplits(self.scales.y.min ?? 0, self.scales.y.max ?? 1),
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
            ...(style.fill === undefined ? {} : { fill: style.fill }),
            // Markers only where samples lie at least 14 px apart (as with
            // the former 2 px line): a lone sample shows, a dense tail does not.
            points: { space: 14 },
            spanGaps: false,
          };
        }),
      ],
    };
  }

  /** A dotted vertical line at each restart inside the drawn span. */
  function drawMarkers(self: uPlot): void {
    const min = self.scales.x.min;
    const max = self.scales.x.max;
    let drawn = 0;
    if (min !== undefined && max !== undefined) {
      const ctx = self.ctx;
      const ratio = uPlot.pxRatio || 1;
      const { top, height: h } = self.bbox;
      ctx.save();
      ctx.strokeStyle = chartColours().text;
      ctx.lineWidth = ratio;
      ctx.setLineDash([2 * ratio, 3 * ratio]);
      for (const t of markers) {
        if (t < min || t > max) continue;
        const x = Math.round(self.valToPos(t, "x", true));
        ctx.beginPath();
        ctx.moveTo(x, top);
        ctx.lineTo(x, top + h);
        ctx.stroke();
        drawn++;
      }
      ctx.restore();
    }
    container.dataset.markers = String(drawn);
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
<p class="visually-hidden chart-summary-text" id={summaryId}>{seriesSummary(title, series, formatValue)}</p>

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

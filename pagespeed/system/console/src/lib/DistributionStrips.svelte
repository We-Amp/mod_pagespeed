<!--
  SPDX-License-Identifier: Apache-2.0
  Copyright (c) 2026 We-Amp B.V.
-->

<script lang="ts">
  // Distributions as strips on one logarithmic time axis: a step-area of each
  // histogram's density (each strip drawn to its own height), gridlines at the
  // axis's ticks, marks at p50 and p90 with their values and a dashed tick at
  // p99, each shown only with enough samples above it. Every strip of every
  // panel that uses the same axis puts one time at one x. A strip is one
  // image with a label; its bins are hover targets, not tab stops; the page
  // puts a table with the same figures next to it (`describedby`). A compact
  // strip sits in a table row whose cells carry its name and figures.
  import { formatCount, formatCountOf } from "$lib/utils/format";
  import { formatMicros, formatPercentile, percentileFromBuckets } from "$lib/utils/html-cache-latency";
  import {
    LATENCY_AXIS,
    axisX,
    logBins,
    percentileVisible,
    tickLabel,
    toMicros,
    type DistributionStrip,
    type LogAxis,
    type LogBinOptions,
  } from "$lib/utils/log-bins";

  let {
    strips,
    axis = LATENCY_AXIS,
    marks = [50, 90, 99],
    describedby,
    testid,
    heading,
    axisLabels = true,
    noun = ["page", "pages"],
    compact = false,
    height = 40,
    valueFormat = formatPercentile,
    tickFormat = tickLabel,
    rangeFormat = formatMicros,
    markValue,
    binOptions = {},
  }: {
    strips: readonly DistributionStrip[];
    /** One axis for every strip of a card. */
    axis?: LogAxis;
    /** p50 and p90 as marks with values, p99 as a dashed tick; each only with ten samples above it. */
    marks?: readonly (50 | 90 | 99)[];
    /** The id of the table with the same figures. */
    describedby: string;
    testid: string;
    /** The panel's name, above its strips ("Other visitors"). */
    heading?: string;
    /** The tick labels under the last strip (wide screens; a phone prints the first and last under each strip). */
    axisLabels?: boolean;
    /** What a sample is, one and many ("page", "pages"). */
    noun?: readonly [string, string];
    /** A strip inside a table row: no name or count above it and no values beside the marks (the row's cells carry them). */
    compact?: boolean;
    /** The strip's height in px. */
    height?: number;
    /** A value on the axis (a mark, a bin's range) in words; the default reads microseconds ("5.6 ms"). */
    valueFormat?: (v: number) => string;
    /** A tick or an axis end in words ("10 ms"). */
    tickFormat?: (v: number) => string;
    /** A bin's ends in its hover text ("1.00 ms"). */
    rangeFormat?: (v: number) => string;
    /** A mark's value in words, or null to leave the mark out (a percentile its bucket cannot place); default valueFormat. */
    markValue?: (p: 50 | 90 | 99, v: number) => string | null;
    /** How buckets become bins (logBins). */
    binOptions?: LogBinOptions;
  } = $props();

  const W = 1000;
  const H = 40;
  const TOP = 3;
  const gridX = $derived(axis.gridUs.map((us) => ({ us, x: axisX(us, axis) })));
  const ends = $derived([gridX[0], gridX[gridX.length - 1]].filter((g) => g !== undefined));

  interface Mark {
    p: 50 | 90 | 99;
    us: number;
    x: number;
    text: string;
  }
  interface Placed extends Mark {
    /** Where the value is printed: left of the mark, right of it, or not at all (it is in the label and the table). */
    side: "left" | "right" | null;
  }

  function view(strip: DistributionStrip) {
    const { bins, clampedLow, clampedHigh, n } = logBins(strip.histogram.buckets, strip.unit, axis, binOptions);
    let d = `M0,${H}`;
    for (const b of bins) {
      const y = (H - (H - TOP) * b.density).toFixed(1);
      d += ` L${(axisX(b.startUs, axis) * W).toFixed(1)},${y} L${(axisX(b.limitUs, axis) * W).toFixed(1)},${y}`;
    }
    d += ` L${W},${H} Z`;
    const sample = { buckets: [...strip.histogram.buckets], min: strip.histogram.min, max: strip.histogram.max };
    const shown: Mark[] = [];
    for (const p of marks) {
      if (!percentileVisible(p, n)) continue;
      const v = percentileFromBuckets(sample, p);
      if (v === null) continue;
      const us = toMicros(v, strip.unit);
      const value = markValue === undefined ? valueFormat(us) : markValue(p, us);
      if (value === null) continue;
      shown.push({ p, us, x: axisX(us, axis), text: `p${p} ${value}` });
    }
    const clamps = [
      clampedLow > 0 ? `${formatCount(clampedLow)} under ${tickFormat(axis.minUs)}` : null,
      clampedHigh > 0 ? `${formatCount(clampedHigh)} over ${tickFormat(axis.maxUs)}` : null,
    ].filter((c) => c !== null);
    const label = [
      `${strip.name ?? strip.label}: ${formatCountOf(n, noun[0], noun[1])}`,
      ...shown.map((m) => m.text),
      ...clamps,
    ].join(", ");
    return { bins, n, d, shown, clamps, label };
  }

  /**
   * Prints each mark's value beside it where it fits inside the strip without
   * touching another's: p50 to the left of its mark, the others to the
   * right, each trying the other side before giving up. Widths are estimated
   * from the text at the strip's measured width.
   */
  function place(shown: readonly Mark[], width: number): Placed[] {
    if (width <= 0) return shown.map((m) => ({ ...m, side: null }));
    const taken: [number, number][] = [];
    return shown.map((m) => {
      // A generous estimate (7.5 px a character plus the padding): a label that does not fit is left out, never cut.
      const w = (m.text.length * 7.5 + 8) / width;
      const sides: ("left" | "right")[] = m.p === 50 ? ["left", "right"] : ["right", "left"];
      for (const side of sides) {
        const span: [number, number] = side === "left" ? [m.x - w, m.x] : [m.x, m.x + w];
        if (span[0] < 0 || span[1] > 1) continue;
        if (taken.some(([a, b]) => span[0] < b && a < span[1])) continue;
        taken.push(span);
        return { ...m, side };
      }
      return { ...m, side: null };
    });
  }

  /** A bin's samples for its hover text: a spread bin holds a share of a bucket, said as about a whole number. */
  function binCount(c: number): string {
    if (Number.isInteger(c)) return formatCountOf(c, noun[0], noun[1]);
    const whole = Math.max(1, Math.round(c));
    return `about ${formatCountOf(whole, noun[0], noun[1])}`;
  }

  let width = $state(0);
</script>

<div class="strips" class:compact data-testid={testid}>
  {#if heading}<p class="panel-heading">{heading}</p>{/if}
  {#each strips as strip (strip.key)}
    {@const v = view(strip)}
    <div class="strip" data-strip={strip.key} data-tone={strip.cls ?? "part-neutral"}>
      {#if !compact}
        <p class="strip-head">
          <span class="strip-name">{strip.label}</span>
          <span class="strip-count">{formatCountOf(v.n, noun[0], noun[1])}{#if v.clamps.length > 0}{" "}({v.clamps.join(", ")}){/if}</span>
        </p>
      {/if}
      {#if v.n === 0}
        <p class="strip-empty">No samples yet.</p>
      {:else}
        <div class="strip-plot" role="img" aria-label={v.label} aria-describedby={describedby} data-chart="strip" bind:clientWidth={width}>
          <!-- The wrapper is the image and carries its name; the drawing inside is not a second, unnamed one. -->
          <svg viewBox="0 0 {W} {H}" preserveAspectRatio="none" class="strip-svg" style:height="{height}px" aria-hidden="true">
            {#each gridX as g (g.us)}
              <line class="grid" x1={g.x * W} x2={g.x * W} y1="0" y2={H} data-grid={g.us} vector-effect="non-scaling-stroke" />
            {/each}
            <path class="area" d={v.d} vector-effect="non-scaling-stroke" />
            <line class="base" x1="0" x2={W} y1={H - 0.5} y2={H - 0.5} vector-effect="non-scaling-stroke" />
            {#if !compact}
              {#each v.bins as b, i (i)}
                {#if b.count > 0}
                  <rect class="bin" x={axisX(b.startUs, axis) * W} width={(axisX(b.limitUs, axis) - axisX(b.startUs, axis)) * W} y="0" height={H}>
                    <title>{rangeFormat(b.startUs)} to {rangeFormat(b.limitUs)}: {binCount(b.count)}</title>
                  </rect>
                {/if}
              {/each}
            {/if}
            {#each v.shown as m (m.p)}
              <line class="mark" class:dashed={m.p === 99} x1={m.x * W} x2={m.x * W} y1={m.p === 99 ? H * 0.45 : 0} y2={H} data-mark={m.p} vector-effect="non-scaling-stroke" />
            {/each}
          </svg>
          {#if !compact}
            <div class="mark-labels">
              {#each place(v.shown, width) as m (m.p)}
                {#if m.side !== null}
                  <span class="mark-label" class:p99={m.p === 99} class:left={m.side === "left"} style:left="{m.x * 100}%">{m.text}</span>
                {/if}
              {/each}
            </div>
          {/if}
          <div class="ends" aria-hidden="true">
            <!-- Keyed by position: with one gridline the first and the last tick are the same. -->
            {#each ends as g, i (i)}<span style:left="{g.x * 100}%">{tickFormat(g.us)}</span>{/each}
          </div>
        </div>
      {/if}
    </div>
  {/each}
  {#if axisLabels}
    <div class="axis" aria-hidden="true">
      {#each gridX as g (g.us)}<span style:left="{g.x * 100}%">{tickFormat(g.us)}</span>{/each}
    </div>
  {/if}
</div>

<style>
  .strips {
    min-width: 0;
  }
  .panel-heading {
    margin: 0 0 var(--ps-space-xs);
    font-size: var(--ps-font-size-sm);
    font-weight: 600;
  }
  .strip + .strip {
    margin-top: var(--ps-space-sm);
  }
  [data-tone="part-1"] {
    --tone: var(--ps-chart-1);
  }
  [data-tone="part-2"] {
    --tone: var(--ps-chart-2);
  }
  [data-tone="part-3"] {
    --tone: var(--ps-chart-3);
  }
  [data-tone="part-neutral"],
  [data-tone="part-4"] {
    --tone: var(--ps-chart-neutral);
  }
  .strip-head {
    display: flex;
    max-width: none;
    flex-wrap: wrap;
    justify-content: space-between;
    gap: 0 var(--ps-space-sm);
    margin: 0;
    font-size: var(--ps-font-size-sm);
  }
  .strip-name {
    font-weight: 600;
  }
  .strip-count,
  .strip-empty {
    color: var(--ps-text-secondary);
    font-size: var(--ps-font-size-xs);
  }
  .strip-empty {
    margin: 0;
  }
  .strip-plot {
    position: relative;
  }
  .strip-svg {
    display: block;
    width: 100%;
    height: 40px;
    overflow: visible;
  }
  .grid {
    stroke: var(--ps-chart-grid);
    stroke-width: 1;
  }
  .area {
    fill: color-mix(in srgb, var(--tone) 30%, var(--ps-surface));
    stroke: var(--tone);
    stroke-width: 1.5;
  }
  .base {
    stroke: var(--tone);
    stroke-width: 1;
  }
  .bin {
    fill: transparent;
  }
  .bin:hover {
    fill: color-mix(in srgb, var(--tone) 15%, transparent);
  }
  .mark {
    stroke: var(--ps-text);
    stroke-width: 2;
  }
  .mark.dashed {
    stroke: var(--ps-text-secondary);
    stroke-width: 1.5;
    stroke-dasharray: 3 2;
  }
  .mark-labels,
  .ends,
  .axis {
    position: relative;
    height: 1.1rem;
    font-size: var(--ps-font-size-xs);
    font-variant-numeric: tabular-nums;
    white-space: nowrap;
  }
  .mark-label,
  .ends > span,
  .axis > span {
    position: absolute;
    top: 0;
  }
  .mark-label {
    padding: 0 3px;
  }
  .mark-label.left {
    transform: translateX(-100%);
  }
  .mark-label.p99 {
    color: var(--ps-text-secondary);
  }
  .ends > span,
  .axis > span {
    color: var(--ps-text-secondary);
    transform: translateX(-50%);
  }
  .axis {
    margin-top: var(--ps-space-xs);
  }
  /* A phone shows the first and the last tick under every strip, not the axis under the panel. */
  .ends {
    display: none;
  }
  @media (max-width: 639px) {
    .ends {
      display: block;
    }
    .axis {
      display: none;
    }
    .ends > span:first-child {
      transform: none;
    }
    .ends > span:last-child {
      transform: translateX(-100%);
    }
  }
</style>

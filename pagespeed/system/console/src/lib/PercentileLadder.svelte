<!--
  SPDX-License-Identifier: Apache-2.0
  Copyright (c) 2026 We-Amp B.V.
-->

<script lang="ts">
  // A row's percentiles on the card's time axis, inside a table row whose
  // cells give the same values: a dot at p50, a bar from p50 to p90, a line
  // on to p99. A percentile the row has too few samples for is not drawn.
  // Hover shows the value; the marks are not tab stops (the row's cells are
  // the figures).
  import { formatPercentile } from "$lib/utils/html-cache-latency";
  import { LATENCY_AXIS, axisX, tickLabel, type LogAxis } from "$lib/utils/log-bins";

  let {
    p50,
    p90,
    p99,
    axis = LATENCY_AXIS,
    cls = "part-neutral",
  }: {
    /** In µs; null when not shown. */
    p50: number | null;
    p90: number | null;
    p99: number | null;
    axis?: LogAxis;
    cls?: string;
  } = $props();

  const W = 1000;
  const H = 14;
  const x = (us: number) => axisX(us, axis) * W;
  const ends = $derived([axis.gridUs[0], axis.gridUs[axis.gridUs.length - 1]]);
</script>

<span class="ladder" data-tone={cls} data-chart="ladder">
  <svg viewBox="0 0 {W} {H}" preserveAspectRatio="none" class="ladder-svg">
    {#each axis.gridUs as g (g)}
      <line class="grid" x1={x(g)} x2={x(g)} y1="0" y2={H} vector-effect="non-scaling-stroke" />
    {/each}
    {#if p50 !== null && p90 !== null && p99 !== null}
      <line class="tail" x1={x(p90)} x2={x(p99)} y1={H / 2} y2={H / 2} vector-effect="non-scaling-stroke"><title>p99 {formatPercentile(p99)}</title></line>
      <line class="tail" x1={x(p99)} x2={x(p99)} y1={H * 0.2} y2={H * 0.8} data-mark="99" vector-effect="non-scaling-stroke" />
    {/if}
    {#if p50 !== null && p90 !== null}
      <rect class="body" x={x(p50)} width={Math.max(2, x(p90) - x(p50))} y={H / 2 - 2.5} height="5" data-mark="90"><title>p50 {formatPercentile(p50)} to p90 {formatPercentile(p90)}</title></rect>
    {/if}
    {#if p50 !== null}
      <line class="dot" x1={x(p50)} x2={x(p50)} y1={H / 2} y2={H / 2} data-mark="50" vector-effect="non-scaling-stroke"><title>p50 {formatPercentile(p50)}</title></line>
    {/if}
  </svg>
  <span class="ends">{#each ends as g, i (i)}<span style:left="{axisX(g, axis) * 100}%">{tickLabel(g)}</span>{/each}</span>
</span>

<style>
  .ladder {
    display: block;
    min-width: 7rem;
  }
  [data-tone="part-1"] {
    --tone: var(--ps-chart-1);
  }
  [data-tone="part-2"] {
    --tone: var(--ps-chart-2);
  }
  [data-tone="part-neutral"] {
    --tone: var(--ps-chart-neutral);
  }
  .ladder-svg {
    display: block;
    width: 100%;
    height: 14px;
    overflow: visible;
  }
  .grid {
    stroke: var(--ps-chart-grid);
  }
  .tail {
    stroke: var(--tone);
    stroke-width: 1.5;
  }
  .body {
    fill: color-mix(in srgb, var(--tone) 45%, var(--ps-surface));
  }
  /* A round cap on a zero-length line: a dot that keeps its shape when the svg stretches. */
  .dot {
    stroke: var(--tone);
    stroke-width: 8;
    stroke-linecap: round;
  }
  .ends {
    display: none;
  }
  @media (max-width: 639px) {
    .ends {
      display: block;
      position: relative;
      height: 1.1rem;
      font-size: var(--ps-font-size-xs);
      color: var(--ps-text-secondary);
      white-space: nowrap;
    }
    .ends > span {
      position: absolute;
      top: 0;
    }
    .ends > span:last-child {
      transform: translateX(-100%);
    }
  }
</style>

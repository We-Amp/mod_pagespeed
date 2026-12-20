<!--
  SPDX-License-Identifier: Apache-2.0
  Copyright (c) 2026 We-Amp B.V.
-->

<script lang="ts" module>
  /**
   * The narrowest container the flow is tried in, in px. Below it the page
   * shows its bar form. From this width the flow shows only while its labels
   * and heads, measured with the fonts and text spacing in force, fit their
   * room (`onfit`); otherwise the page shows the bar form there too.
   */
  export const FLOW_MIN_WIDTH = 1120;

  /**
   * Whether a drawn flow's labels and heads fit: every label inside its
   * column's room and clear of the marks, and no head wider than its column.
   */
  export function flowFits(flow: HTMLElement): boolean {
    const origin = flow.getBoundingClientRect();
    const marks = [...flow.querySelectorAll(".flow-mark")].map((m) => m.getBoundingClientRect());
    const hits = (a: DOMRect, b: DOMRect) => a.left < b.right && b.left < a.right && a.top < b.bottom && b.top < a.bottom;
    for (const label of flow.querySelectorAll<HTMLElement>(".flow-label")) {
      const box = label.getBoundingClientRect();
      if (box.left < origin.left + Number(label.dataset.minX) - 0.5) return false;
      if (box.right > origin.left + Number(label.dataset.maxX) + 0.5) return false;
      if (marks.some((m) => hits(box, m))) return false;
    }
    for (const head of flow.querySelectorAll<HTMLElement>(".flow-head")) {
      if (head.scrollWidth > head.clientWidth + 0.5) return false;
    }
    return true;
  }
  /** The widest the flow is drawn, in px; a wider container centres it. */
  export const FLOW_MAX_WIDTH = 1400;
</script>

<script lang="ts">
  // A flow diagram: columns of nodes joined by ribbons whose width is the
  // share of the whole (flow-layout.ts). Only a node's coloured edge is to
  // scale; its label has no fill and no border. The diagram is one image
  // with a label and a text description (`describedby`); the ribbons carry
  // hover titles and are no tab stops. The edges take the theme's part
  // classes, so in forced colours they carry the parts' patterns.
  import { FLOW_LINE, FLOW_MARK, flowLayout, type FlowSpec } from "$lib/utils/flow-layout";

  let {
    spec,
    width,
    label,
    describedby,
    testid,
    onfit,
  }: {
    spec: FlowSpec;
    /** The width to draw at, in px: the container's. */
    width: number;
    /** The image's name: what flows, with its figures. */
    label: string;
    /** The id of the description (the flow as text). */
    describedby: string;
    testid: string;
    /**
     * Told whether the labels fit, after each layout: null when drawn and
     * not yet measured, then true or false. Measured again when the flow, a
     * label or a head changes size (another width, font or text spacing) and
     * once the fonts are ready.
     */
    onfit?: (fits: boolean | null) => void;
  } = $props();

  const layout = $derived(flowLayout(spec, width));
  const px = (n: number) => `${Math.round(n * 100) / 100}px`;

  // The measure runs in the next frame, after the layout has settled; its
  // answer may replace the flow, which ends the watch.
  function fitWatch(node: HTMLElement, _drawn: unknown) {
    let frame = 0;
    let gone = false;
    const measure = () => {
      frame = 0;
      if (!gone) onfit?.(flowFits(node));
    };
    const schedule = () => {
      if (frame === 0 && !gone) frame = requestAnimationFrame(measure);
    };
    const observer = typeof ResizeObserver === "function" ? new ResizeObserver(schedule) : null;
    const watch = () => {
      observer?.disconnect();
      observer?.observe(node);
      for (const el of node.querySelectorAll(".flow-label, .flow-head")) observer?.observe(el);
      schedule();
    };
    onfit?.(null);
    watch();
    void document.fonts?.ready.then(schedule);
    return {
      update: watch,
      destroy() {
        gone = true;
        observer?.disconnect();
        if (frame !== 0) cancelAnimationFrame(frame);
      },
    };
  }
</script>

<div
  class="flow"
  role="img"
  aria-label={label}
  aria-describedby={describedby}
  data-chart="flow"
  data-testid={testid}
  style:width={px(layout.width)}
  use:fitWatch={layout}
>
  <!-- The heads share one grid cell, each at its column's place, so the row is as tall as the tallest head. -->
  <div class="flow-heads" aria-hidden="true">
    {#each layout.heads as h, i (i)}
      <div class="flow-head" data-col={i} style:margin-left={px(h.x)} style:width={px(h.w)}>{h.text}</div>
    {/each}
  </div>
  <div class="flow-body" style:height={px(layout.height)}>
  <svg class="flow-svg" width={layout.width} height={layout.height} viewBox="0 0 {layout.width} {layout.height}" aria-hidden="true">
    {#each layout.ribbons as r (`${r.from}-${r.to}`)}
      <path class="ribbon ribbon-{r.cls}" d={r.d} data-from={r.from} data-to={r.to} data-width={r.width}><title>{r.title}</title></path>
    {/each}
  </svg>
  {#each layout.marks as m, i (i)}
    <span class="flow-mark {m.cls}" data-node={m.node} style:left={px(m.x)} style:top={px(m.y)} style:width={px(FLOW_MARK)} style:height={px(m.h)} aria-hidden="true"></span>
  {/each}
  {#each layout.labels as l (l.node)}
    <div
      class="flow-label"
      class:end={l.align === "end"}
      data-node={l.node}
      data-col={l.col}
      data-min-x={l.minX}
      data-max-x={l.maxX}
      style:left={l.align === "start" ? px(l.x) : null}
      style:right={l.align === "end" ? px(layout.width - l.x) : null}
      style:top={px(l.y)}
      style:line-height={px(FLOW_LINE)}
      aria-hidden="true"
    >
      {#each l.lines as line, k (k)}
        <span class="flow-line" class:name={k === 0}>{line}</span>
      {/each}
    </div>
  {/each}
  </div>
</div>

<style>
  .flow {
    margin-inline: auto;
    font-size: var(--ps-font-size-sm);
  }

  .flow-heads {
    display: grid;
    margin-bottom: var(--ps-space-sm);
  }

  .flow-body {
    position: relative;
  }

  .flow-svg {
    position: absolute;
    inset: 0;
    overflow: visible;
  }

  /* A ribbon is a light tint of its part's colour, so the marks at its ends
     carry the colour and the ribbon only the way. */
  .ribbon {
    stroke: none;
  }

  .ribbon-part-1 {
    fill: color-mix(in srgb, var(--ps-chart-1) 28%, transparent);
  }

  .ribbon-part-2 {
    fill: color-mix(in srgb, var(--ps-chart-2) 28%, transparent);
  }

  .ribbon-part-3 {
    fill: color-mix(in srgb, var(--ps-chart-3) 28%, transparent);
  }

  .ribbon-part-4 {
    fill: color-mix(in srgb, var(--ps-chart-neutral-2) 40%, transparent);
  }

  .ribbon-part-origin {
    fill: color-mix(in srgb, var(--ps-chart-neutral) 32%, transparent);
  }

  .ribbon:hover {
    fill-opacity: 0.6;
  }

  .flow-head {
    grid-area: 1 / 1;
    font-weight: 600;
    line-height: 1.3;
  }

  .flow-mark {
    position: absolute;
  }

  /* No fill and no border: a label's size is not a value. */
  .flow-label {
    position: absolute;
    display: flex;
    flex-direction: column;
    white-space: nowrap;
    font-variant-numeric: tabular-nums;
  }

  .flow-label.end {
    align-items: flex-end;
    text-align: right;
  }

  .flow-line.name {
    font-weight: 600;
  }
</style>

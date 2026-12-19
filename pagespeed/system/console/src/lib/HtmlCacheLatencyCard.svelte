<!--
  SPDX-License-Identifier: Apache-2.0
  Copyright (c) 2026 We-Amp B.V.
-->

<script lang="ts">
  // The HTML cache page's "Serving latency" card: p50/p90/p99 per outcome
  // and visitor class from the module's daemon_html_latency_*_us histograms
  // (html-cache-latency.ts holds the arithmetic and the wording). The page
  // reads the histograms and picks the time range; this card draws the rows
  // it is given.
  import { formatCount } from "$lib/utils/format";
  import type { PercentileCell } from "$lib/utils/histograms";
  import {
    HTML_CACHE_LATENCY_TEXT as text,
    LATENCY_PERCENTILES,
    formatMicros,
    type LatencyRowKey,
    type LatencyRowView,
  } from "$lib/utils/html-cache-latency";

  let { rows, stale = false }: { rows: LatencyRowView[] | null; stale?: boolean } = $props();

  let picked: LatencyRowKey | null = $state(null);
  // The row whose distribution is drawn: the one picked, else the first with samples.
  const selected = $derived(rows?.find((r) => r.key === picked) ?? rows?.find((r) => r.count > 0) ?? null);
</script>

{#snippet cell(c: PercentileCell)}
  {#if c.kind === "value"}
    <td class="num">{formatMicros(c.value)}</td>
  {:else if c.kind === "under"}
    <td class="num coarse" title="In the bucket from 0 to {formatMicros(c.limit)}: no finer value can be read">under {formatMicros(c.limit)}</td>
  {:else if c.kind === "range"}
    <td class="num coarse" title="In the bucket [{formatMicros(c.start)}, {formatMicros(c.limit)}): no finer value can be read">{formatMicros(c.start)}–{formatMicros(c.limit)}</td>
  {:else if c.kind === "over"}
    <td class="num coarse" title="In the open top bucket from {formatMicros(c.start)}: no finer value can be read">{formatMicros(c.start)} or more</td>
  {:else}
    <td class="num" title={text.fewSamples}>—</td>
  {/if}
{/snippet}

<div class="card latency-card" data-testid="html-cache-latency">
    <h3 class="minor-title" id="html-cache-latency-heading">{text.heading}</h3>
    <p class="note">{text.intro}</p>
    {#if stale}<p class="note" role="status" data-testid="html-cache-latency-stale">{text.stale}</p>{/if}
    {#if rows}
      <!-- svelte-ignore a11y_no_noninteractive_tabindex -->
      <div class="table-frame" role="region" aria-labelledby="html-cache-latency-heading" tabindex="0">
        <table class="data-inline latency-table" data-testid="html-cache-latency-table">
          <caption class="visually-hidden">{text.tableCaption}</caption>
          <thead>
            <tr>
              <th scope="col">{text.row}</th>
              <th scope="col" class="num">{text.samples}</th>
              {#each LATENCY_PERCENTILES as p (p)}<th scope="col" class="num">p{p}</th>{/each}
            </tr>
          </thead>
          <tbody>
            {#each rows as row (row.key)}
              <tr data-testid="html-cache-latency-row-{row.key}">
                <th scope="row">
                  {#if row.count > 0}
                    <button type="button" class="row-select" aria-pressed={selected?.key === row.key} title={text.chartPick} onclick={() => (picked = row.key)}>{row.label}</button>
                  {:else}
                    {row.label}
                  {/if}
                </th>
                {#if row.count === 0}
                  <td class="num muted" colspan={1 + LATENCY_PERCENTILES.length}>{text.noSamples}</td>
                {:else}
                  <td class="num">{formatCount(row.count)}</td>
                  {#each row.cells as c, i (i)}{@render cell(c)}{/each}
                {/if}
              </tr>
            {/each}
          </tbody>
        </table>
      </div>
      {#if selected && selected.bins.length > 0}
        <table class="data-inline latency-chart" data-testid="html-cache-latency-chart">
          <caption>{text.chartCaption}: {selected.label}</caption>
          <thead>
            <tr><th scope="col">{text.chartRange}</th><th scope="col" class="num">{text.chartCount}</th><th scope="col"><span class="visually-hidden">{text.chartBar}</span></th></tr>
          </thead>
          <tbody>
            {#each selected.bins as bin (bin.label)}
              <tr>
                <th scope="row" class="bin-label">{bin.label}</th>
                <td class="num">{formatCount(bin.count)}</td>
                <td class="bar-cell">{#if bin.count > 0}<span class="bar-fill latency-bar" style:width="{Math.max(2, bin.width)}%"></span>{/if}</td>
              </tr>
            {/each}
          </tbody>
        </table>
      {/if}
    {/if}
    <p class="note">{text.note}</p>
</div>

<style>
  .latency-card {
    margin: var(--ps-space-md) 0;
  }
  .latency-card > :global(* + *) {
    margin-top: var(--ps-space-sm);
  }
  .latency-table th[scope="row"] {
    font-weight: normal;
    text-align: left;
  }
  .row-select {
    padding: 0;
    border: 0;
    background: none;
    color: var(--ps-primary);
    font: inherit;
    text-align: left;
    text-decoration: underline;
    cursor: pointer;
  }
  .row-select[aria-pressed="true"] {
    font-weight: 600;
    text-decoration: none;
  }
  /* A bound or a range instead of a figure: set apart from exact values. */
  .coarse {
    color: var(--ps-text-secondary);
  }
  .bin-label {
    white-space: nowrap;
    font-weight: normal;
  }
  .bar-cell {
    width: 60%;
    min-width: 6rem;
  }
  .latency-bar {
    height: 0.75rem;
    border-radius: 2px;
  }
</style>

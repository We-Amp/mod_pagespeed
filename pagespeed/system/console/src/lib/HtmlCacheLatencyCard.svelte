<!--
  SPDX-License-Identifier: Apache-2.0
  Copyright (c) 2026 We-Amp B.V.
-->

<script lang="ts">
  // The HTML cache panel's "Serving latency" card: p50/p90/p99 per outcome
  // and visitor class from the module's daemon_html_latency_*_us histograms
  // (html-cache-latency.ts holds the arithmetic and the wording). The panel
  // mounts it only when the module has those histograms
  // (daemon_html_latency_since_ms is in its statistics); a failed read shows
  // nothing here.
  import { usePolling } from "$lib/api/polling.svelte";
  import { useConsole } from "$lib/api/context";
  import { formatCount, formatIsoTitle, formatSpan } from "$lib/utils/format";
  import type { PercentileCell } from "$lib/utils/histograms";
  import {
    HTML_CACHE_LATENCY_TEXT as text,
    LATENCY_PERCENTILES,
    advanceWindow,
    formatMicros,
    latencyRows,
    latencySamples,
    latencySinceText,
    latencySnapshot,
    windowSamples,
    type LatencyRowKey,
    type LatencySnapshot,
  } from "$lib/utils/html-cache-latency";

  let { sinceMs }: { sinceMs: number | null } = $props();

  const { api } = useConsole();
  // The reads kept for the window view (html-cache-latency.ts, advanceWindow).
  let history: LatencySnapshot[] = [];
  const poll = usePolling(async () => {
    const response = await api.getHistograms();
    // sinceMs comes from the panel's own statistics poll, so right after a
    // restart it can lag this read by one refresh; the window then starts
    // over on the bucket drop and once more on the new stamp, which is harmless.
    const at = Date.now();
    const current = latencySnapshot(response, at, sinceMs);
    const state = advanceWindow(history, current);
    history = state.history;
    return {
      at,
      since: latencySinceText(sinceMs, at),
      sinceIso: sinceMs === null ? null : formatIsoTitle(sinceMs),
      all: latencyRows(latencySamples(response)),
      // After a restart the window is empty: every row reads "no samples" until the next read.
      window: state.reset ? latencyRows(new Map()) : state.base === null ? null : latencyRows(windowSamples(state.base, current) ?? new Map()),
      windowSpanS: state.base === null ? 0 : (at - state.base.at) / 1000,
      reset: state.reset,
    };
  }, 60_000);

  let view: "all" | "window" = $state("all");
  let picked: LatencyRowKey | null = $state(null);
  const data = $derived(poll.data);
  const rows = $derived(data === null ? null : view === "all" ? data.all : data.window);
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

{#if data}
  <div class="card latency-card" data-testid="html-cache-latency">
    <h3 class="minor-title" id="html-cache-latency-heading">{text.heading}</h3>
    <p class="note">{text.intro}</p>
    {#if poll.error}<p class="note" role="status" data-testid="html-cache-latency-stale">{text.stale}</p>{/if}
    <div class="control-group" role="group" aria-label={text.views}>
      <button type="button" class="btn btn-secondary btn-compact" aria-pressed={view === "all"} onclick={() => (view = "all")}>{text.viewAll}</button>
      <button type="button" class="btn btn-secondary btn-compact" aria-pressed={view === "window"} onclick={() => (view = "window")}>{text.viewWindow}</button>
    </div>
    {#if view === "all"}
      <p class="note" data-testid="html-cache-latency-since">
        {#if data.since !== null}{text.since} <time datetime={data.sinceIso} title={data.sinceIso}>{data.since}</time>.{:else}{text.sinceUnknown}{/if}
      </p>
    {:else if data.reset}
      <p class="note" data-testid="html-cache-latency-window">{text.windowReset}</p>
    {:else if data.window === null}
      <p class="note" data-testid="html-cache-latency-window">{text.windowWaiting}</p>
    {:else}
      <p class="note" data-testid="html-cache-latency-window">{text.windowSpan} {formatSpan(data.windowSpanS)}.</p>
    {/if}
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
{/if}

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

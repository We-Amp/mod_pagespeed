<!--
  SPDX-License-Identifier: Apache-2.0
  Copyright (c) 2024-2026 We-Amp B.V.
-->

<script lang="ts">
  import { usePolling } from "$lib/api/polling.svelte";
  import LoadError from "$lib/LoadError.svelte";
  import PageHeader from "$lib/PageHeader.svelte";
  import RefreshNotice from "$lib/RefreshNotice.svelte";
  import { bucketWidths, bucketShares, percentileCell, type PercentileCell, unitForHistogram } from "$lib/utils/histograms";
  import { nameSegments } from "$lib/utils/stat-table";
  import { formatCount, formatPercent, formatSig } from "$lib/utils/format";
  import { settledCount } from "$lib/utils/filter-status";
  import type { HistogramJson } from "$lib/api/types";
  import { useConsole } from "$lib/api/context";

  const { api } = useConsole();

  let updatedAt = $state<number | null>(null);
  const histograms = usePolling(
    () =>
      api.getHistograms().then((h) => {
        updatedAt = Date.now();
        return h;
      }),
    10000,
  );

  let search = $state("");
  let selectedIndex = $state(0);

  let rows = $derived(histograms.data?.histograms ?? []);

  let filteredIndices = $derived.by(() => {
    if (!rows.length) return [];
    const indices = rows.map((_, i) => i);
    if (!search) return indices;
    const q = search.toLowerCase();
    return indices.filter((i) => rows[i].name.toLowerCase().includes(q));
  });

  // Ensure selectedIndex is valid after filtering.
  let effectiveSelected = $derived(
    filteredIndices.includes(selectedIndex)
      ? selectedIndex
      : (filteredIndices[0] ?? 0),
  );

  let selected = $derived.by(
    (): HistogramJson | undefined => rows[effectiveSelected],
  );
  let widths = $derived.by(() => bucketWidths(selected?.buckets ?? []));
  let shares = $derived.by(() =>
    bucketShares(selected?.buckets ?? [], selected?.count ?? 0),
  );

  // The count, read out once the filter box is quiet (never on a refresh).
  let countStatus = $state("");
  const announceCount = settledCount((text) => (countStatus = text));

  function selectHistogram(index: number) {
    selectedIndex = index;
  }

  function toggleAutoRefresh() {
    if (histograms.autoRefresh) {
      histograms.stop();
    } else {
      histograms.start();
    }
  }
</script>

<!-- A percentile cell, only as precise as its bucket (see percentileCell): the bound or the range is on
     screen, and the title says why. -->
{#snippet percentile(cell: PercentileCell)}
  {#if cell.kind === "value"}
    <td class="num">{formatSig(cell.value)}</td>
  {:else if cell.kind === "under"}
    <td class="num coarse" title="In the bucket from 0 to {formatCount(cell.limit)}: no finer value can be read">under {formatCount(cell.limit)}</td>
  {:else if cell.kind === "range"}
    <td class="num coarse" title="In the bucket [{formatCount(cell.start)}, {formatCount(cell.limit)}): no finer value can be read">{formatCount(cell.start)}–{formatCount(cell.limit)}</td>
  {:else if cell.kind === "over"}
    <td class="num coarse" title="In the open top bucket from {formatCount(cell.start)}: no finer value can be read">{formatCount(cell.start)} or more</td>
  {:else}
    <td class="num" title="No value within the recorded range">—</td>
  {/if}
{/snippet}

<div class="page">
  <PageHeader
    title="Histograms"
    subtitle="How long operations took and how large cache entries are, as distributions."
    updatedAt={updatedAt}
    refresh={{
      autoRefresh: histograms.autoRefresh,
      intervalMs: 10000,
      onToggle: toggleAutoRefresh,
      onRefresh: () => histograms.refresh(),
    }}
  >
    {#snippet toolbar()}
      <input
        type="text"
        class="search-input field field-search"
        placeholder="Filter histograms by name…"
        aria-label="Filter histograms by name"
        bind:value={search}
        oninput={() => announceCount(() => `${filteredIndices.length} of ${rows.length} histograms`)}
      />
      <span class="visually-hidden" role="status" data-testid="histograms-count-status">{countStatus}</span>
    {/snippet}
  </PageHeader>

  {#if histograms.loading}
    <p class="loading">Loading histograms…</p>
  {:else if histograms.error && !histograms.data}
    <LoadError error={histograms.error} noun="the histograms" onretry={() => histograms.refresh()} />
  {:else if rows.length === 0}
    <p class="muted">No histogram data available.</p>
  {:else}
    <RefreshNotice error={histograms.error} {updatedAt} nextAt={histograms.nextAt} />

    {#if filteredIndices.length === 0}
      <p class="muted">No histograms match your filter.</p>
    {:else}
      <!-- A table that may scroll sideways is a named region that takes keyboard focus (WCAG 2.1.1). -->
      <!-- svelte-ignore a11y_no_noninteractive_tabindex -->
      <div class="table-frame table-frame-tall histogram-wrapper" role="region" aria-label="Histogram summary" tabindex="0">
        <table class="data data-dense histogram-table">
          <thead>
            <tr>
              <th scope="col">Histogram</th>
              <th scope="col" class="num">Unit</th>
              <th scope="col" class="num">Count</th>
              <th scope="col" class="num">Avg</th>
              <th scope="col" class="num">Std dev</th>
              <th scope="col" class="num">Min</th>
              <th scope="col" class="num">Median</th>
              <th scope="col" class="num">Max</th>
              <th scope="col" class="num">90%</th>
              <th scope="col" class="num">95%</th>
              <th scope="col" class="num">99%</th>
            </tr>
          </thead>
          <tbody>
            {#each filteredIndices as idx}
              {@const row = rows[idx]}
              <tr
                class="summary-row"
                class:selected={effectiveSelected === idx}
                onclick={() => selectHistogram(idx)}
              >
                <th scope="row" class="name-cell">
                  <button
                    type="button"
                    class="row-select"
                    aria-pressed={effectiveSelected === idx}
                    onclick={(e) => {
                      e.stopPropagation();
                      selectHistogram(idx);
                    }}
                  >{#each nameSegments(row.name) as part, i (i)}{part}<wbr />{/each}</button>
                </th>
                <td class="num">{unitForHistogram(row.name)}</td>
                <td class="num">{formatCount(row.count)}</td>
                <td class="num">{row.avg === null ? "—" : formatSig(row.avg)}</td>
                <td class="num">{row.stddev === null ? "—" : formatSig(row.stddev)}</td>
                <td class="num">{row.min === null ? "—" : formatSig(row.min)}</td>
                {@render percentile(percentileCell(row.median, row))}
                <td class="num">{row.max === null ? "—" : formatSig(row.max)}</td>
                {@render percentile(percentileCell(row.p90, row))}
                {@render percentile(percentileCell(row.p95, row))}
                {@render percentile(percentileCell(row.p99, row))}
              </tr>
            {/each}
          </tbody>
        </table>
      </div>

      <p class="note" data-testid="histograms-percentile-note">
        A percentile is only as precise as the bucket it falls in: in a wide bucket it reads "under" the bucket's end,
        or the bucket's range; "—" has no value within the recorded minimum and maximum. The bucket view below shows the buckets.
      </p>

      {#if selected?.buckets.length}
        <!-- svelte-ignore a11y_no_noninteractive_tabindex -->
        <div class="card detail-wrapper" role="region" aria-label="Buckets of {selected.name}" tabindex="0">
          <h2 class="minor-title detail-title">{selected.name}</h2>
          <table class="data data-dense detail-table">
            <thead>
              <tr>
                <th scope="col">Bucket</th>
                <th scope="col" class="num">Count</th>
                <th scope="col" class="num">%</th>
                <th scope="col" class="num">Cumulative %</th>
                <th scope="col">Distribution</th>
              </tr>
            </thead>
            <tbody>
              {#each selected.buckets as bucket, i}
                <tr>
                  <th scope="row" class="bucket-range">[{bucket.start}, {bucket.limit})</th>
                  <td class="num">{bucket.count}</td>
                  <td class="num">{formatPercent(shares[i].percent)}</td>
                  <td class="num">{formatPercent(shares[i].cumulative)}</td>
                  <td class="bar-cell">
                    <div class="bar bar-fill" style="width: {Math.max(2, widths[i])}%"
                    ></div>
                  </td>
                </tr>
              {/each}
            </tbody>
          </table>
        </div>
      {/if}
    {/if}
  {/if}
</div>

<style>
  .histogram-wrapper {
    margin-bottom: var(--ps-space-md);
  }

  .histogram-table,
  .detail-table {
    font-family: var(--ps-font-mono);
  }

  /* Eleven columns fit a laptop-sized window: a smaller size, tight cells. */
  .histogram-table {
    font-size: var(--ps-font-size-xs);
  }
  .histogram-table :global(th),
  .histogram-table :global(td) {
    padding-left: var(--ps-space-xs);
    padding-right: var(--ps-space-xs);
  }

  .summary-row {
    cursor: pointer;
    transition: background-color 0.15s;
  }

  .summary-row.selected {
    background-color: var(--ps-primary-light);
  }

  /* Long counter names break at their separators (<wbr>), so the
     percentile columns stay on screen. */
  .name-cell {
    font-weight: 500;
    word-break: keep-all;
    min-width: 9rem;
  }

  .row-select {
    padding: 0;
    border: 0;
    background: none;
    color: inherit;
    font: inherit;
    font-weight: 500;
    text-align: left;
    cursor: pointer;
  }

  .detail-wrapper {
    overflow: auto;
    max-height: 40vh;
  }

  /* A bound or a range instead of a figure: set apart from exact values. */
  .coarse {
    color: var(--ps-text-secondary);
  }

  .bucket-range {
    white-space: nowrap;
  }

  .bar-cell {
    width: 40%;
  }

  /* A bucket's share: the shared bar fill, at this table's height. */
  .bar {
    height: 16px;
    border-radius: 2px;
  }
</style>

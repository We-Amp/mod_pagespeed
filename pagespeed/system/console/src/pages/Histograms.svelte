<!--
  SPDX-License-Identifier: Apache-2.0
  Copyright (c) 2024-2026 We-Amp B.V.
-->

<script lang="ts">
  import { tick } from "svelte";
  // Every histogram the module keeps, as a distribution: the timings on one
  // shared logarithmic axis (1 µs to 10 s) so one time sits at one x in every
  // row, grouped so the rows an operator reads first come first; sizes on a
  // bytes axis of their own; lookup counts, which carry no information here,
  // in a closed group. A row is a tab stop; the selected row's buckets are
  // shown below, drawn larger and as a table.
  import { usePolling } from "$lib/api/polling.svelte";
  import DistributionStrips from "$lib/DistributionStrips.svelte";
  import LoadError from "$lib/LoadError.svelte";
  import PageHeader from "$lib/PageHeader.svelte";
  import ScopeChip from "$lib/ScopeChip.svelte";
  import RefreshNotice from "$lib/RefreshNotice.svelte";
  import {
    SIZE_AXIS,
    TIME_AXIS,
    detailAxis,
    detailTitle,
    histogramPage,
    markValue,
    percentileText,
    rangeRows,
    rowBinOptions,
    statText,
    stripFormats,
    type HistogramRow,
  } from "$lib/utils/histograms";
  import { formatCount } from "$lib/utils/format";
  import { settledCount } from "$lib/utils/filter-status";
  import { axisX, tickLabel, type DistributionStrip, type LogAxis } from "$lib/utils/log-bins";
  import { scrollRegion } from "$lib/utils/scroll-region";
  import { nameSegments } from "$lib/utils/stat-table";
  import { sinceLabel, sinceSentence, startedWord, type StartedWord } from "$lib/utils/since";
  import type { StatsResponse } from "$lib/api/types";
  import { useConsole } from "$lib/api/context";

  const { api, scope } = useConsole();

  /** A statistics answer this old or newer (another page's, or the findings' own read) dates the page; without one the page reads the statistics itself. */
  const START_READ_MAX_AGE_MS = 5 * 60_000;

  let updatedAt = $state<number | null>(null);
  let startMs = $state<number | null>(null);
  /** What the web server did at `startMs`: started or reloaded. */
  let started = $state<StartedWord>("started");
  /** The samples of the last histogram answer: fewer now means the web server restarted. */
  let lastSamples = 0;
  /** The latest start-time read: an older one that answers late is ignored. */
  let startRead = 0;

  /** The web server's start time, from a recent statistics answer or a read of its own (the page's first, one after a restart and one without samples: always its own); null when unknown or the read fails. */
  async function readStart(fresh: boolean): Promise<{ ms: number; started: StartedWord } | null> {
    const recent = fresh ? undefined : api.recentReply<StatsResponse>("/stats_json", START_READ_MAX_AGE_MS);
    const stats = recent === undefined ? await api.getStats().catch(() => undefined) : "data" in recent ? recent.data : undefined;
    const start = stats?.variables?.process_start_ms;
    return typeof start === "number" && Number.isFinite(start) && start > 0 ? { ms: start, started: startedWord(stats?.variables) } : null;
  }

  const histograms = usePolling(
    () =>
      api.getHistograms().then((h) => {
        updatedAt = Date.now();
        const samples = (h.histograms ?? []).reduce((sum, x) => sum + (Number.isFinite(x.count) ? x.count : 0), 0);
        const restarted = samples < lastSamples;
        lastSamples = samples;
        if (restarted) startMs = null;
        const read = ++startRead;
        void readStart(restarted || samples === 0 || read === 1).then((start) => {
          if (read !== startRead) return;
          startMs = start?.ms ?? null;
          started = start?.started ?? "started";
        });
        return h;
      }),
    10000,
  );

  let search = $state("");
  let selectedKey = $state<string | null>(null);
  let detailEl = $state<HTMLElement | null>(null);
  /** Select a row; when its detail (under the lists) is off screen, bring it into view. */
  function choose(key: string): void {
    if (selectedKey === key && detailEl !== null) return;
    selectedKey = key;
    void tick().then(() => {
      const top = detailEl?.getBoundingClientRect().top;
      if (detailEl !== null && top !== undefined && (top < 0 || top > window.innerHeight - 48)) detailEl.scrollIntoView({ block: "start" });
    });
  }

  let page = $derived(histogramPage(histograms.data?.histograms ?? [], search));
  let timeRows = $derived(page.groups.flatMap((g) => g.rows));
  let listed = $derived([...timeRows, ...page.sizes, ...page.others, ...page.uninformative]);
  let selected = $derived(listed.find((r) => r.key === selectedKey) ?? timeRows[0] ?? listed[0]);
  let since = $derived(updatedAt === null ? "" : sinceSentence(sinceLabel(startMs, updatedAt), "web server", updatedAt, started));

  // The count, read out once the filter box is quiet (never on a refresh).
  let countStatus = $state("");
  const announceCount = settledCount((text) => (countStatus = text));

  function toggleAutoRefresh() {
    if (histograms.autoRefresh) {
      histograms.stop();
    } else {
      histograms.start();
    }
  }

  function strip(row: HistogramRow): DistributionStrip {
    return {
      key: row.key,
      label: row.name ?? row.raw,
      histogram: row.sample,
      unit: row.kind === "time" && row.unit !== null ? row.unit : "us",
      cls: row.n < 20 ? "part-neutral" : "part-1",
    };
  }

  const NOUN = ["sample", "samples"] as const;
  const PERCENTILES = [50, 90, 99] as const;

  /** The tick labels of an axis, in the header of the column that draws on it. */
  function ticks(axis: LogAxis, format: (v: number) => string) {
    const at = axis === TIME_AXIS ? [axis.minUs, ...axis.gridUs, axis.maxUs] : [axis.minUs, ...axis.gridUs];
    return at.map((v) => ({ v, x: axisX(v, axis), text: format(v) }));
  }
</script>

{#snippet name(row: HistogramRow)}
  {#if row.name !== null}
    <span class="row-name">{row.name}</span>
    {#if row.note !== null}<span class="row-note">{row.note}</span>{/if}
  {/if}
  <span class="row-raw">{@render raw(row.raw)}</span>{#if row.serverWide && !scope.isGlobal}<ScopeChip label="whole server" />{/if}
{/snippet}

<!-- A raw name breaks after its separators, never inside a word. -->
{#snippet raw(text: string)}{#each nameSegments(text) as part, i (i)}{part}<wbr />{/each}{/snippet}

{#snippet pick(row: HistogramRow)}
  <button type="button" class="row-select" aria-pressed={selected?.key === row.key} onclick={() => choose(row.key)}>
    {@render name(row)}
  </button>
  {#if row.link !== null}<a class="row-link" href={row.link.href}>{row.link.text}</a>{/if}
{/snippet}

{#snippet percentiles(row: HistogramRow)}
  {#each PERCENTILES as p (p)}
    {@const c = percentileText(row, p)}
    <td class="num" class:coarse={c.title !== null && c.text !== "—"} title={c.title} data-label="p{p}">{c.text}</td>
  {/each}
{/snippet}

{#snippet axisHead(axis: LogAxis, format: (v: number) => string, label: string)}
  <span class="visually-hidden">{label}</span>
  <span class="axis-head" aria-hidden="true">
    {#each ticks(axis, format) as t (t.v)}<span class:start={t.x <= 0} class:end={t.x >= 1} style:left="{t.x * 100}%">{t.text}</span>{/each}
  </span>
{/snippet}

<!-- Each row's strip is described by its own row (its name and figures), never by the whole table. -->
{#snippet stripRows(rows: HistogramRow[], axis: LogAxis, idPrefix: string)}
  {#each rows as row, i (row.key)}
    {@const f = stripFormats(row)}
    <tr id="{idPrefix}-{i}" class="summary-row" class:selected={selected?.key === row.key} data-testid="histogram-row-{row.key}" onclick={() => choose(row.key)}>
      <th scope="row" class="name-cell">{@render pick(row)}</th>
      <td class="num" data-label="Samples">{formatCount(row.n)}</td>
      <td class="strip-cell">
        <DistributionStrips
          strips={[strip(row)]}
          {axis}
          marks={[50]}
          compact
          height={24}
          axisLabels={false}
          noun={NOUN}
          valueFormat={f.value}
          tickFormat={f.tick}
          rangeFormat={f.range}
          markValue={(p) => markValue(row, p)}
          binOptions={rowBinOptions(row)}
          describedby="{idPrefix}-{i}"
          testid="histogram-strip-{row.key}"
        />
      </td>
      {@render percentiles(row)}
    </tr>
  {/each}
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
        type="search"
        class="search-input field field-search"
        placeholder="Search histograms…"
        aria-label="Filter histograms by name"
        bind:value={search}
        oninput={() => announceCount(() => `${page.shown} of ${page.all} histograms`)}
      />
      <span class="visually-hidden" role="status" data-testid="histograms-count-status">{countStatus}</span>
    {/snippet}
  </PageHeader>

  {#if histograms.loading}
    <p class="loading">Loading histograms…</p>
  {:else if histograms.error && !histograms.data}
    <LoadError error={histograms.error} noun="the histograms" onretry={() => histograms.refresh()} />
  {:else if page.all === 0}
    <p class="muted" data-testid="histograms-empty">No histogram samples {since.charAt(0).toLowerCase()}{since.slice(1)}. They come with the pages and files the module handles.</p>
  {:else}
    <RefreshNotice error={histograms.error} {updatedAt} nextAt={histograms.nextAt} />

    {#if page.shown === 0}
      <p class="muted">No histograms match your filter.</p>
    {:else}
      <div class="sections">
        {#if timeRows.length > 0}
          <section class="card" aria-labelledby="histograms-timings-heading" data-testid="histograms-timings">
            <div class="timings-head">
              <h2 class="minor-title" id="histograms-timings-heading">Timings</h2>
              <p class="note" data-testid="histograms-since">{since} · select a row to see its buckets</p>
            </div>
            <!-- The page scrolls the rows, not a box inside it. A table that scrolls sideways is a named region that takes keyboard focus (WCAG 2.1.1). -->
            <!-- svelte-ignore a11y_no_noninteractive_tabindex -->
            <div class="table-frame timings-frame" role="region" aria-label="Histogram summary" tabindex="0">
              <table class="data data-dense histogram-table" id="histograms-timings-table">
                <thead>
                  <tr>
                    <th scope="col">What is timed</th>
                    <th scope="col" class="num">Samples</th>
                    <th scope="col" class="strip-col">{@render axisHead(TIME_AXIS, tickLabel, "Distribution, on a logarithmic time axis")}</th>
                    <th scope="col" class="num">p50</th>
                    <th scope="col" class="num">p90</th>
                    <th scope="col" class="num">p99</th>
                  </tr>
                </thead>
                {#each page.groups as group (group.key)}
                  <tbody data-testid="histogram-group-{group.key}">
                    <tr class="group-row">
                      <th scope="rowgroup" colspan="6">{group.label}{#if group.note !== null}<span class="group-note">{group.note}</span>{/if}</th>
                    </tr>
                    {@render stripRows(group.rows, TIME_AXIS, `histograms-timings-${group.key}`)}
                  </tbody>
                {/each}
              </table>
            </div>
            <p class="note" data-testid="histograms-axis-note">Every row shares the time axis above (logarithmic). The mark is p50, where its bucket is narrow enough to place it. A dash: too few samples for that percentile.</p>
            <p class="note">Each row is drawn to its own height, so compare where the humps are, not how tall.</p>
          </section>
        {/if}

        {#if page.sizes.length > 0}
          <section class="card" aria-labelledby="histograms-sizes-heading" data-testid="histograms-sizes">
            <h2 class="minor-title" id="histograms-sizes-heading">Sizes</h2>
            <div class="table-frame" use:scrollRegion={"Size histograms"}>
              <table class="data data-dense histogram-table" id="histograms-sizes-table">
                <thead>
                  <tr>
                    <th scope="col">Histogram</th>
                    <th scope="col" class="num">Samples</th>
                    <th scope="col" class="strip-col">{@render axisHead(SIZE_AXIS, stripFormats(page.sizes[0]).tick, "Distribution, on a logarithmic size axis")}</th>
                    <th scope="col" class="num">p50</th>
                    <th scope="col" class="num">p90</th>
                    <th scope="col" class="num">p99</th>
                  </tr>
                </thead>
                <tbody>
                  {@render stripRows(page.sizes, SIZE_AXIS, "histograms-sizes")}
                </tbody>
              </table>
            </div>
          </section>
        {/if}

        {#if page.others.length > 0}
          <section class="card" aria-labelledby="histograms-others-heading" data-testid="histograms-others">
            <h2 class="minor-title" id="histograms-others-heading">Other values</h2>
            <div class="table-frame" use:scrollRegion={"Other histograms"}>
              <table class="data data-dense histogram-table">
                <thead>
                  <tr>
                    <th scope="col">Histogram</th>
                    <th scope="col" class="num">Samples</th>
                    <th scope="col" class="num">p50</th>
                    <th scope="col" class="num">p90</th>
                    <th scope="col" class="num">p99</th>
                  </tr>
                </thead>
                <tbody>
                  {#each page.others as row (row.key)}
                    <tr class="summary-row" class:selected={selected?.key === row.key} data-testid="histogram-row-{row.key}" onclick={() => choose(row.key)}>
                      <th scope="row" class="name-cell">{@render pick(row)}</th>
                      <td class="num" data-label="Samples">{formatCount(row.n)}</td>
                      {@render percentiles(row)}
                    </tr>
                  {/each}
                </tbody>
              </table>
            </div>
          </section>
        {/if}

        {#if page.uninformative.length > 0}
          <details class="card not-informative" open={search.trim() !== ""} data-testid="histograms-not-informative">
            <summary>Not informative <span class="group-count">{page.uninformative.length}</span></summary>
            <p class="note">Keys per cache lookup.</p>
            <div class="table-frame" use:scrollRegion={"Histograms that carry no information"}>
              <table class="data data-dense histogram-table">
                <thead>
                  <tr>
                    <th scope="col">Histogram</th>
                    <th scope="col" class="num">Samples</th>
                    <th scope="col" class="num">Mean</th>
                  </tr>
                </thead>
                <tbody>
                  {#each page.uninformative as row (row.key)}
                    <tr class="summary-row" class:selected={selected?.key === row.key} data-testid="histogram-row-{row.key}" onclick={() => choose(row.key)}>
                      <th scope="row" class="name-cell">{@render pick(row)}</th>
                      <td class="num" data-label="Samples">{formatCount(row.n)}</td>
                      <td class="num" data-label="Mean">{statText(row, row.mean)}</td>
                    </tr>
                  {/each}
                </tbody>
              </table>
            </div>
          </details>
        {/if}

        {#if selected !== undefined}
          {@const ranges = rangeRows(selected)}
          {@const f = stripFormats(selected)}
          {@const drawn = selected.kind === "time" || selected.kind === "size"}
          <section class="card detail" aria-labelledby="histogram-detail-heading" data-testid="histogram-detail" bind:this={detailEl}>
            <h2 class="minor-title" id="histogram-detail-heading">{detailTitle(selected)}</h2>
            <p class="detail-raw">
              <span class="row-raw">{@render raw(selected.raw)}</span>
              {#if selected.kind === "time"}<span class="detail-unit"> · {selected.unit === "ms" ? "whole milliseconds" : "microseconds"}</span>{/if}
              {#if selected.kind === "size"}<span class="detail-unit"> · bytes</span>{/if}
              {#if selected.kind === "cls"}<span class="detail-unit"> · recorded times 1,000, shown as CLS</span>{/if}
            </p>
            <table class="data-inline detail-stats" data-testid="histogram-detail-stats">
              <tbody>
                <tr><th scope="row">Samples</th><td class="num">{formatCount(selected.n)}</td></tr>
                <tr><th scope="row">Mean</th><td class="num">{statText(selected, selected.mean)}</td></tr>
                <tr><th scope="row">Std dev</th><td class="num">{statText(selected, selected.stddev)}</td></tr>
                <tr><th scope="row">Min</th><td class="num">{statText(selected, selected.sample.min)}</td></tr>
                <tr><th scope="row">Max</th><td class="num">{statText(selected, selected.sample.max)}</td></tr>
              </tbody>
            </table>
            {#if drawn}
              <DistributionStrips
                strips={[{ ...strip(selected), label: "Distribution", name: selected.name ?? selected.raw }]}
                axis={selected.kind === "size" ? SIZE_AXIS : detailAxis(selected)}
                height={110}
                noun={NOUN}
                valueFormat={f.value}
                tickFormat={f.tick}
                rangeFormat={f.range}
                markValue={(p) => markValue(selected, p)}
                binOptions={rowBinOptions(selected)}
                describedby="histogram-buckets-table"
                testid="histogram-detail-strip"
              />
            {/if}
            <details class="buckets" open={!drawn} data-testid="histogram-buckets">
              <summary>Buckets as a table</summary>
              <table class="data-inline buckets-table" id="histogram-buckets-table">
                <thead>
                  <tr>
                    <th scope="col">Range</th>
                    <th scope="col" class="num">Samples</th>
                    <th scope="col" class="num">Share</th>
                    <th scope="col" class="num">Running share</th>
                  </tr>
                </thead>
                <tbody>
                  {#each ranges as r (r.label)}
                    <tr>
                      <th scope="row">{r.label}</th>
                      <td class="num">{formatCount(r.count)}</td>
                      <td class="num">{r.share}</td>
                      <td class="num">{r.running}</td>
                    </tr>
                  {/each}
                </tbody>
              </table>
            </details>
          </section>
        {/if}
      </div>
    {/if}
  {/if}
</div>

<style>
  .sections {
    display: flex;
    flex-direction: column;
    gap: var(--ps-space-md);
  }
  .timings-head {
    display: flex;
    flex-wrap: wrap;
    align-items: baseline;
    justify-content: space-between;
    gap: 0 var(--ps-space-md);
  }
  .timings-head > p {
    margin: 0;
  }

  .group-row th {
    padding-top: var(--ps-space-sm);
    font-weight: 600;
    background: var(--ps-bg-tertiary);
  }
  .group-note {
    margin-left: var(--ps-space-sm);
    font-weight: 400;
    color: var(--ps-text-secondary);
  }

  .summary-row {
    cursor: pointer;
  }
  /* The selected row: a 3 px bar at its leading edge. */
  .summary-row.selected {
    background-color: var(--ps-bg-secondary);
    box-shadow: inset 3px 0 0 var(--ps-primary);
  }

  /* Long names break between words, never through them. */
  .name-cell {
    word-break: keep-all;
    min-width: 12rem;
    max-width: 28rem;
  }
  .row-select {
    display: block;
    padding: 0;
    border: 0;
    background: none;
    color: inherit;
    font: inherit;
    text-align: left;
    cursor: pointer;
  }
  .row-name,
  .row-note,
  .row-raw {
    display: block;
  }
  .row-name {
    font-weight: 500;
  }
  .row-note,
  .group-count {
    color: var(--ps-text-secondary);
    font-size: var(--ps-font-size-xs);
  }
  .row-raw {
    font-family: var(--ps-font-mono);
    font-size: var(--ps-font-size-xs);
    color: var(--ps-text-secondary);
  }
  /* A pressed row takes the palette's selected colours in forced colours: its second lines follow them. */
  .row-select[aria-pressed="true"] .row-note,
  .row-select[aria-pressed="true"] .row-raw {
    color: inherit;
  }
  .row-link {
    font-size: var(--ps-font-size-xs);
  }

  .strip-col,
  .strip-cell {
    width: 34%;
    min-width: 12rem;
  }
  .strip-cell {
    padding-top: calc(var(--ps-space-xs) + 2px);
  }
  /* The column's hidden name is placed in its own header cell, so it scrolls (and is clipped) with the table. */
  .strip-col {
    position: relative;
  }
  /* The axis's ticks in the column's header: the ends aligned inside, the rest centred on their x. */
  .axis-head {
    position: relative;
    display: block;
    height: 1.1rem;
    font-size: var(--ps-font-size-xs);
    font-weight: 400;
    color: var(--ps-text-secondary);
    white-space: nowrap;
  }
  .axis-head > span {
    position: absolute;
    top: 0;
    transform: translateX(-50%);
  }
  .axis-head > .start {
    transform: none;
  }
  .axis-head > .end {
    transform: translateX(-100%);
  }
  @media (max-width: 1279px) {
    .axis-head > span:nth-child(even) {
      display: none;
    }
  }

  .coarse {
    color: var(--ps-text-secondary);
  }

  .not-informative summary {
    cursor: pointer;
    font-weight: 600;
  }

  .detail-raw {
    margin: 0 0 var(--ps-space-sm);
  }
  .detail-raw .row-raw {
    display: inline;
  }
  .detail-unit {
    font-size: var(--ps-font-size-xs);
    color: var(--ps-text-secondary);
  }
  .detail-stats {
    margin: 0 0 var(--ps-space-md);
  }
  .detail-stats th {
    color: var(--ps-text-secondary);
  }
  .buckets {
    margin-top: var(--ps-space-md);
  }
  .buckets summary {
    cursor: pointer;
  }
  .buckets-table {
    margin-top: var(--ps-space-xs);
  }
  .buckets-table .num {
    text-align: right;
    font-variant-numeric: tabular-nums;
  }

  /* A phone stacks each row: its name on a line of its own, then its strip
     across the width (the axis's first and last tick under it), then its
     figures as name and value pairs, so every figure is on screen. */
  @media (max-width: 639px) {
    .histogram-table,
    .histogram-table tbody {
      display: block;
    }
    .histogram-table thead {
      position: absolute;
      width: 1px;
      height: 1px;
      overflow: hidden;
      clip-path: inset(50%);
      white-space: nowrap;
    }
    .histogram-table tbody tr {
      display: flex;
      flex-wrap: wrap;
      gap: 0 var(--ps-space-md);
    }
    .histogram-table tbody th,
    .histogram-table .strip-cell {
      display: block;
      flex: 1 0 100%;
      min-width: 0;
      max-width: none;
      width: auto;
    }
    .histogram-table td.num {
      display: flex;
      flex-direction: column;
      text-align: left;
      border-bottom: 0;
    }
    .histogram-table td[data-label]::before {
      content: attr(data-label);
      content: attr(data-label) / "";
      font-size: var(--ps-font-size-xs);
      color: var(--ps-text-secondary);
    }
    .histogram-table .strip-cell {
      order: 1;
      border-bottom: 0;
      padding-bottom: 0;
    }
    .histogram-table td.num {
      order: 2;
    }
  }
</style>

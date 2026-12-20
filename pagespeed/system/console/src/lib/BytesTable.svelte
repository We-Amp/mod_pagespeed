<!--
  SPDX-License-Identifier: Apache-2.0
  Copyright (c) 2026 We-Amp B.V.
-->

<script lang="ts">
  // A savings table by type: per row the original and sent sizes, the saving
  // and how much smaller, with a bar that repeats the row's figures (hidden
  // from assistive technology; the cells are what is read out). Shared by
  // the cards that count savings in bytes.
  import { formatBytes, formatSignedBytes } from "$lib/utils/format";
  import { BYTES_PART, BYTES_PART_LABEL, type BytesTable } from "$lib/utils/savings-cards";
  import { COLUMNS, TERMS } from "$lib/data/terms";

  let {
    table,
    testid,
    name,
    warming = false,
  }: {
    table: BytesTable;
    testid: string;
    /** The card's name, for the table's accessible name. */
    name: string;
    /** Too early on the card's clock: the share is said in words. */
    warming?: boolean;
  } = $props();

  const TOO_EARLY = TERMS.tooEarly;
</script>

<div class="bytes-legend" aria-hidden="true">
  {#each table.legend as key (key)}
    <span class="legend-item"><span class="split-swatch {BYTES_PART[key]}"></span>{BYTES_PART_LABEL[key]}</span>
  {/each}
</div>
<!-- svelte-ignore a11y_no_noninteractive_tabindex -->
<div class="table-scroll" role="region" aria-label="Sizes, {name}" tabindex="0">
  <table class="data-inline breakdown bytes-table" data-testid={testid} aria-label="{name}, by type">
    <thead>
      <tr>
        <th scope="col">{COLUMNS.type}</th>
        <!-- The bars repeat the figures beside them: hidden from assistive technology, header and cells alike. -->
        <th scope="col" class="graphic" aria-hidden="true"></th>
        <th scope="col" class="num">{COLUMNS.original}</th>
        <th scope="col" class="num">{COLUMNS.sent}</th>
        <th scope="col" class="num">{COLUMNS.saved}</th>
        <th scope="col" class="num">{COLUMNS.smallerBy}</th>
      </tr>
    </thead>
    <tbody>
      {#each [...table.rows, table.total] as r (r.key)}
        <tr class:total-row={r.key === "total"} data-testid="{testid}-{r.key}">
          <th scope="row">{r.label}</th>
          <!-- The bar repeats the row's figures: the cells are what is read out. -->
          <td class="graphic" aria-hidden="true">
            <span class="split-bar bytes-bar">
              {#each r.parts as p (p.key)}
                {#if p.bytes > 0}
                  <span class="bar-fill {BYTES_PART[p.key]}" style:flex-grow={p.bytes} title="{r.label}: {p.label} {formatBytes(p.bytes)}"></span>
                {/if}
              {/each}
            </span>
          </td>
          <td class="num">{formatBytes(r.original)}</td>
          <td class="num">{formatBytes(r.sent)}</td>
          <td class="num">{formatSignedBytes(r.saved)}</td>
          <!-- Too early on this card's clock: the share is said in words, as the module's table does. -->
          <td class="num">{warming ? TOO_EARLY : r.smallerBy}</td>
        </tr>
      {/each}
    </tbody>
  </table>
</div>

<style>
  .bytes-legend {
    display: flex;
    flex-wrap: wrap;
    gap: 0 var(--ps-space-md);
    margin: var(--ps-space-sm) 0 var(--ps-space-xs);
    font-size: var(--ps-font-size-xs);
    color: var(--ps-text-secondary);
  }
  /* The bar column takes the room the figures leave. */
  .bytes-table {
    width: 100%;
  }
  .bytes-table .graphic {
    width: 40%;
    min-width: 6rem;
  }
  .bytes-bar {
    margin: 0;
  }
  /* In a narrow card the bars give way to the figures they repeat. */
  @container (max-width: 30rem) {
    .bytes-table .graphic,
    .bytes-legend {
      display: none;
    }
  }
  .total-row {
    font-weight: 600;
  }
  /* In a very narrow window the table steps down a size, sets its headings
     lighter and closes its columns up, so it stays inside the card. */
  @media (max-width: 360px) {
    .breakdown {
      font-size: var(--ps-font-size-xs);
    }
    .breakdown thead th {
      font-weight: 500;
    }
    .breakdown th, .breakdown td {
      padding-right: var(--ps-space-xs);
    }
    .breakdown th:last-child, .breakdown td:last-child {
      padding-right: 0;
    }
  }
  /* A stacked bar: one .bar-fill per share, sized by its count. The track
     shows only in the gaps, so two shares read apart whatever their fills:
     also where the user's palette paints every fill in one colour. */
  .split-bar {
    display: flex;
    gap: 2px;
    height: 12px;
    border-radius: var(--ps-border-radius);
    overflow: hidden;
    background: var(--ps-surface);
    margin: 0 0 var(--ps-space-xs);
  }
  .split-swatch {
    display: inline-block;
    width: 0.75em;
    height: 0.75em;
    margin-right: var(--ps-space-xs);
    border-radius: 2px;
    vertical-align: baseline;
  }
  .legend-item {
    display: inline-flex;
    align-items: center;
  }
  .table-scroll {
    overflow-x: auto;
  }
</style>

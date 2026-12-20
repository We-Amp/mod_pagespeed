<!--
  SPDX-License-Identifier: Apache-2.0
  Copyright (c) 2026 We-Amp B.V.
-->

<script lang="ts">
  // A ranked list of reasons, one table per group, largest first. A list
  // with a base draws each bar on the share scale of that base (the track is
  // 100% of it); a list without one scales its bars to the longest row and
  // says so. The bar is a column of the table, so the figures beside it are
  // what a screen reader reads.
  import { formatCount, formatShare } from "$lib/utils/format";
  import { OUTCOME_TEXT as text, type RankedList } from "$lib/utils/html-cache-outcomes";

  let {
    list,
    barClass = "part-neutral",
    fixableClass = "part-1",
    testid,
  }: {
    list: RankedList;
    /** The part class of the bars (theme.css): a list that breaks down one part of a bar takes its class. */
    barClass?: string;
    /** The part class of the bars in "You can change these". */
    fixableClass?: string;
    testid: string;
  } = $props();

  const longest = $derived(Math.max(1, ...list.groups.flatMap((g) => g.rows.map((r) => r.count))));
  const width = (count: number, percent: number | null) =>
    list.base === null ? (count / longest) * 100 : percent === null ? 0 : Math.min(100, percent);
</script>

<div class="ranked" data-testid={testid}>
  {#each list.groups as group (group.kind)}
    <table class="data-inline ranked-table" data-testid="{testid}-{group.kind}" data-group={group.kind}>
      <caption>{group.kind === "fixable" ? text.fixable : text.expected}</caption>
      <thead>
        <tr>
          <th scope="col" class="reason-head">{text.reason}</th>
          <th scope="col" class="num num-head">{list.countLabel}</th>
          {#if list.base !== null}<th scope="col" class="num num-head">{text.share}</th>{/if}
          <th scope="col" class="bar-head"><span class="visually-hidden">{list.base === null ? text.bar : `Share of ${list.baseNoun}`}</span></th>
        </tr>
      </thead>
      <tbody>
        {#each group.rows as row (row.code)}
          <tr data-reason={row.code}>
            <th scope="row" title={row.code}>
              {row.label}
              {#if row.label !== row.code}<code class="row-code">{row.code}</code>{/if}
              {#if row.note}<span class="row-note">{row.note}</span>{/if}
              <span class="bar-track phone-bar" aria-hidden="true"><span class="bar-fill {group.kind === 'fixable' ? fixableClass : barClass}" style:width="{width(row.count, row.percent)}%"></span></span>
            </th>
            <td class="num">{formatCount(row.count)}</td>
            {#if list.base !== null}<td class="num">{formatShare(row.percent)}</td>{/if}
            <td class="bar-cell" aria-hidden="true">
              <span class="bar-track"><span class="bar-fill {group.kind === 'fixable' ? fixableClass : barClass}" style:width="{width(row.count, row.percent)}%" data-width={width(row.count, row.percent)}></span></span>
            </td>
          </tr>
        {/each}
      </tbody>
    </table>
  {/each}
  {#if list.base === null && list.groups.length > 0}<p class="note">{text.longestScale}</p>{/if}
</div>

<style>
  /* A fixed layout: long option names in a note wrap inside their column,
     so the list never widens a narrow page. */
  .ranked-table {
    width: 100%;
    table-layout: fixed;
    margin: var(--ps-space-xs) 0 var(--ps-space-sm);
  }
  /* The reason wraps between words; a figure and its head never break. */
  .ranked-table th:not(.num),
  .ranked-table td:not(.num) {
    white-space: normal;
    overflow-wrap: break-word;
  }
  .ranked-table .num {
    white-space: nowrap;
  }
  .reason-head {
    width: 45%;
  }
  /* Room for six digits and the head ("Lookups"). */
  .num-head {
    width: 5.5rem;
  }
  /* Selected with the track's class so it outranks the track's own display rule. */
  .bar-track.phone-bar {
    display: none;
  }
  /* A phone draws the bar under the reason, and the reason takes the room. */
  @media (max-width: 639px) {
    .reason-head {
      width: auto;
    }
    .num-head {
      width: 4.75rem;
    }
    .bar-head,
    .bar-cell {
      display: none;
    }
    .bar-track.phone-bar {
      display: block;
      margin-top: 2px;
    }
  }
  .ranked-table th[scope="row"] {
    font-weight: normal;
    text-align: left;
  }
  .row-code {
    margin-left: var(--ps-space-xs);
    font-size: var(--ps-font-size-xs);
    color: var(--ps-text-secondary);
    overflow-wrap: anywhere;
  }
  .row-note {
    display: block;
    font-size: var(--ps-font-size-xs);
    color: var(--ps-text-secondary);
  }
  .bar-cell {
    min-width: 2rem;
  }
  .bar-track {
    display: block;
    height: 0.75rem;
    background: var(--ps-surface);
    border-radius: 2px;
    box-shadow: inset 0 0 0 1px var(--ps-border);
  }
  .bar-track > .bar-fill {
    height: 100%;
    border-radius: 2px;
  }
</style>

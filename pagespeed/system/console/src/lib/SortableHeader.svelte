<!--
  SPDX-License-Identifier: Apache-2.0
  Copyright (c) 2024-2026 We-Amp B.V.
-->

<script lang="ts">
  // A sortable column header: the sort state on the header cell (aria-sort)
  // and a real button inside it, so it works from the keyboard and screen
  // readers announce the order. The button's hit area covers the whole
  // cell, so the cell that lights up on hover is the target.
  let {
    label,
    active,
    ascending,
    onsort,
    align = "left",
    title,
  }: {
    label: string;
    active: boolean;
    ascending: boolean;
    onsort: () => void;
    align?: "left" | "right";
    /** What the column holds: a tooltip, and the sort button's description for assistive technology. */
    title?: string;
  } = $props();
  const uid = $props.id();
</script>

<th
  scope="col"
  class="sortable"
  class:right={align === "right"}
  aria-sort={active ? (ascending ? "ascending" : "descending") : "none"}
  data-sort-label={label}
  {title}
>
  <button type="button" class="sort-button link-target" onclick={onsort} aria-describedby={title ? `${uid}-what` : undefined}>
    {label}<span class="sort-indicator" aria-hidden="true">{active ? (ascending ? "▲" : "▼") : "↕"}</span>
  </button>{#if title}<span hidden id="{uid}-what">{title}</span>{/if}
</th>

<style>
  /* The cell itself is a table.data header (theme.css). */
  .sortable {
    position: relative;
  }

  .sortable.right {
    text-align: right;
  }

  .sortable:hover {
    background: var(--ps-surface-hover);
  }

  .sort-button {
    padding: 0;
    border: 0;
    background: none;
    color: inherit;
    font: inherit;
    text-align: inherit;
    cursor: pointer;
  }

  .sort-button::after {
    content: "";
    position: absolute;
    inset: 0;
  }

  .sort-indicator {
    margin-left: var(--ps-space-xs);
    /* 11 px at least: the arrow is legible at the label size. */
    font-size: max(0.6875rem, 0.65em);
    color: var(--ps-text-secondary);
  }

  .sortable[aria-sort="ascending"] .sort-indicator,
  .sortable[aria-sort="descending"] .sort-indicator {
    color: var(--ps-primary);
  }
</style>

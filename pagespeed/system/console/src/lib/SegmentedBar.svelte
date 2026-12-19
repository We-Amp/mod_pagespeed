<!--
  SPDX-License-Identifier: Apache-2.0
  Copyright (c) 2026 We-Amp B.V.
-->

<script lang="ts">
  // One whole in parts: a bar whose segments are sized by their counts, each
  // a tab stop that names its part, its count and its share. The parts take
  // the theme's part classes, so a legend swatch with the same class shows
  // the same colour, and in forced colours the same pattern. The page puts a
  // table with the same figures next to it (`describedby`).
  import { formatCount, formatShare } from "$lib/utils/format";

  let {
    parts,
    label,
    describedby,
    testid,
    outlined = false,
  }: {
    parts: readonly { key: string; label: string; count: number; cls: string }[];
    /** What the bar is a whole of. */
    label: string;
    /** The id of the table with the same figures. */
    describedby?: string;
    testid: string;
    /** Drawn as an outline: figures that would be, not figures that are. */
    outlined?: boolean;
  } = $props();

  const total = $derived(parts.reduce((sum, p) => sum + Math.max(0, p.count), 0));
  const text = (p: { label: string; count: number }) => `${p.label}: ${formatCount(p.count)} (${formatShare(total > 0 ? (p.count / total) * 100 : null)})`;
</script>

{#if total > 0}
  <div class="seg-bar" class:outlined role="group" aria-label={label} aria-describedby={describedby} data-chart="segmented" data-testid={testid}>
    {#each parts as p (p.key)}
      {#if p.count > 0}
        <!-- svelte-ignore a11y_no_noninteractive_tabindex -->
        <span
          class="bar-fill seg {p.cls}"
          role="img"
          tabindex="0"
          aria-label={text(p)}
          title={text(p)}
          style:flex-grow={p.count}
          data-part={p.key}
          data-count={p.count}
        ></span>
      {/if}
    {/each}
  </div>
{/if}

<style>
  /* The track shows only in the gaps, so two parts read apart whatever their
     fills: also where the user's palette paints every fill in one colour. */
  .seg-bar {
    display: flex;
    gap: 2px;
    height: 14px;
    margin: var(--ps-space-xs) 0;
    border-radius: var(--ps-border-radius);
    overflow: hidden;
    background: var(--ps-surface);
  }
  .seg {
    flex-basis: 0;
    min-width: 3px;
  }
  .seg:focus-visible {
    outline: 2px solid var(--ps-primary);
    outline-offset: -2px;
  }
  .outlined {
    padding: 2px;
    border: 1px dashed var(--ps-border);
    height: 18px;
  }
</style>

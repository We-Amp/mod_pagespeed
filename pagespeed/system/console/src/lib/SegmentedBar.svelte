<!--
  SPDX-License-Identifier: Apache-2.0
  Copyright (c) 2026 We-Amp B.V.
-->

<script lang="ts">
  // One whole in parts: a bar whose segments are sized by their counts. The
  // bar is one image named with every part, its count and its share, and the
  // page's table with the same figures is its twin (`describedby`), so a
  // keyboard passes it in no stops. Each segment keeps a hover title. The parts take
  // the theme's part classes, so a legend swatch with the same class shows
  // the same colour, and in forced colours the same pattern. The page puts a
  // table with the same figures next to it (`describedby`).
  import { formatCount, formatShares } from "$lib/utils/format";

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
  // The shares are rounded together, so they sum to 100%.
  const shares = $derived.by(() => {
    const list = formatShares(parts.map((p) => p.count));
    return new Map(parts.map((p, i) => [p.key, list[i]]));
  });
  const text = (p: { key: string; label: string; count: number }) => `${p.label}: ${formatCount(p.count)} (${shares.get(p.key) ?? "—"})`;
</script>

{#if total > 0}
  <div
    class="seg-bar"
    class:outlined
    role="img"
    aria-label="{label}. {parts.filter((p) => p.count > 0).map(text).join('; ')}"
    aria-describedby={describedby}
    data-chart="segmented"
    data-testid={testid}
  >
    {#each parts as p (p.key)}
      {#if p.count > 0}
        <span
          class="bar-fill seg {p.cls}"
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
  .outlined {
    padding: 2px;
    border: 1px dashed var(--ps-border);
    height: 18px;
  }
</style>

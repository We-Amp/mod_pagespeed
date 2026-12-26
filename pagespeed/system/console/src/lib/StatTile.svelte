<!-- SPDX-License-Identifier: Apache-2.0 -->
<!-- Copyright (c) 2026 We-Amp B.V. -->

<script lang="ts">
  // A headline figure as a tile: its name, the value, the lines under it and,
  // when the detail is on another page, a link to it. A value that is a share comes with
  // its Ratio (utils/figure.ts), so what it is a share of, the window it
  // covers and the read it comes from are on the page with it: the tile
  // carries the window and the source, the value the share and its base.
  import type { Snippet } from "svelte";
  import type { Ratio } from "$lib/utils/figure";

  let {
    testid,
    label,
    value,
    ratio = null,
    lead = false,
    href,
    link,
    linkTestid,
    tone,
    live = false,
    state = false,
    children,
  }: {
    testid: string;
    label: string;
    value: string;
    /** The share the value states; null when the value is not a share. */
    ratio?: Ratio | null;
    /** The figure the page leads with. */
    lead?: boolean;
    /** The page with the detail; without it the tile has no link. */
    href?: string;
    link?: string;
    linkTestid?: string;
    /** A state's level: a dot before the value carries it in colour, the value in words. */
    tone?: "ok" | "warning" | "error";
    /** The value is a state that can change: a change is announced (role="status"). */
    live?: boolean;
    /** The value is a state in words ("Not enough traffic yet"), not a figure: smaller type, so it does not wrap to three lines. */
    state?: boolean;
    children?: Snippet;
  } = $props();
</script>

<section
  class="card stat-tile"
  data-testid={testid}
  aria-labelledby="{testid}-label"
  data-window={ratio?.window}
  data-source={ratio?.source}
>
  <h2 class="stat-tile-label" id="{testid}-label">{label}</h2>
  <p
    class="stat-tile-value"
    class:stat-tile-value-state={state}
    data-testid={lead ? "overview-lead-figure" : `${testid}-value`}
    data-ratio={ratio === null ? undefined : (ratio.percent ?? "")}
    data-base={ratio?.base}
    role={live ? "status" : undefined}
  >
    {#if tone}<span class="status-dot status-dot-{tone}" aria-hidden="true"></span>{/if}{value}
  </p>
  {@render children?.()}
  {#if href !== undefined && link !== undefined}
    <!-- Several tiles lead to the same page: the tile's name follows the link's, so each link's name is its own. -->
    <a class="stat-tile-link" {href} data-testid={linkTestid}>{link}{#if !label.startsWith(link)}<span class="visually-hidden">{` (${label})`}</span>{/if}</a>
  {/if}
</section>

<!--
  SPDX-License-Identifier: Apache-2.0
  Copyright (c) 2024-2026 We-Amp B.V.
-->

<script lang="ts">
  // How the cache answers a request: three lanes of equal boxes joined by
  // one width of line, and the "Kept in" strip. Nothing is encoded by size
  // and no figure is printed. The numbered list under "Read as text" is the
  // picture's description. Under 640 px the picture is not drawn and the
  // list is open.
  import {
    CACHE_MAP_CAPTION,
    CACHE_MAP_FIGURES_NOTE,
    CACHE_MAP_NOT_IN_USE,
    CACHE_MAP_TITLE,
    cacheMapLanes,
    cacheMapSentences,
    type CacheMapInUse,
  } from "$lib/utils/cache-map";

  interface Props {
    /** Which features the server uses; absent draws the full map. */
    inUse?: CacheMapInUse;
    /** Prints "Figures are in the table above." under the list. */
    figuresNote?: boolean;
    /** The heading level of the map's title. */
    level?: 2 | 3;
    /** A unique prefix for the ids. */
    id?: string;
    /** The width drawn at before the card is measured (a server render). */
    initialWidth?: number;
  }

  let { inUse, figuresNote = false, level = 2, id = "cache-map", initialWidth = 0 }: Props = $props();

  let lanes = $derived(cacheMapLanes(inUse));
  let sentences = $derived(cacheMapSentences(inUse));

  /** The card's width; 0 until measured. */
  // svelte-ignore state_referenced_locally
  let width = $state(initialWidth);
  let wide = $derived(width >= 640);
  let narrow = $derived(width > 0 && width < 640);

  // Geometry, in px of the drawn width.
  const BH = 40;
  let g = $derived.by(() => {
    const W = width;
    const bw = Math.max(132, Math.min(176, W * 0.16));
    return {
      W,
      bw,
      x1: W * 0.2,
      x2: W * 0.42,
      x3: W * 0.63,
      rw: Math.max(214, W * 0.27),
      xs: W - 34,
    };
  });

  const Y1 = 22;
  const YO = 80;
  const YR = 150;
  const Y3 = 232;
  const YO3 = 290;
  const HEIGHT = 340;
</script>

<div class="cache-map" bind:clientWidth={width} data-testid="cache-map">
  <div class="map-head">
    <svelte:element this={`h${level}`} class="card-title map-title" id="{id}-title">{CACHE_MAP_TITLE}</svelte:element>
    <span class="map-caption">{CACHE_MAP_CAPTION}</span>
  </div>

  {#if wide}
    <div
      class="map-picture"
      role="img"
      aria-labelledby="{id}-title"
      aria-describedby="{id}-text"
      data-testid="cache-map-picture"
    >
      <svg class="map-svg" width={g.W} height={HEIGHT} viewBox="0 0 {g.W} {HEIGHT}" aria-hidden="true">
        <defs>
          <marker id="{id}-arrow" viewBox="0 0 8 8" refX="7" refY="4" markerWidth="8" markerHeight="8" orient="auto">
            <path class="arrow" d="M0,0L8,4L0,8Z" />
          </marker>
        </defs>

        <!-- Lane 1: HTML pages. Without the HTML cache only its decision and "yes" branch are muted. -->
        <text class="lane" x="0" y="12">HTML CACHE (experimental){#if !lanes.htmlCache}<tspan class="lane-state" dx="12">{CACHE_MAP_NOT_IN_USE}</tspan>{/if}</text>
        <g>
          <rect class="box" x="0" y={Y1} width={g.bw} height={BH} rx="6" />
          <text class="box-text" x="12" y={Y1 + 25}>HTML page request</text>
          <path class="conn" d="M{g.bw},{Y1 + 20}H{g.x1 - 2}" marker-end="url(#{id}-arrow)" />
          <rect class="box" x={g.x2} y={YO} width={g.bw} height={BH} rx="6" />
          <text class="box-text" x={g.x2 + 12} y={YO + 25}>The origin</text>
          <path class="conn" d="M{g.x1 + g.bw / 2},{Y1 + BH}V{YO + 20}H{g.x2 - 2}" marker-end="url(#{id}-arrow)" />
          <text class="label" x={g.x1 + g.bw / 2 + 8} y={YO + 14}>no</text>
          <path class="conn" d="M{g.x2 + g.bw},{YO + 20}H{g.x3 + 40}V{Y1 + 50}" marker-end="url(#{id}-arrow)" />
          <text class="label" x={g.x2 + g.bw + 10} y={YO + 14}>page</text>
          <rect class="box" x={g.x3} y={Y1} width={g.rw} height="48" rx="6" />
          <text class="box-text" x={g.x3 + 12} y={Y1 + 21}>The module rewrites, the web</text>
          <text class="box-text" x={g.x3 + 12} y={Y1 + 37}>server compresses and sends</text>
          <path class="conn" d="M{g.x3 + g.rw},{Y1 + 24}H{g.xs - 4}" marker-end="url(#{id}-arrow)" />
          <text class="label" x={g.xs} y={Y1 + 28}>sent</text>
        </g>
        <g class:muted={!lanes.htmlCache} data-part="html-decision">
          <rect class="box" class:accent={lanes.htmlCache} x={g.x1} y={Y1} width={g.bw} height={BH} rx="6" />
          {#if lanes.htmlCache}<rect class="accent-bar" x={g.x1} y={Y1} width="4" height={BH} rx="2" />{/if}
          <text class="box-text" x={g.x1 + 12} y={Y1 + 25}>Stored page?</text>
          <path class="conn" d="M{g.x1 + g.bw},{Y1 + 20}H{g.x3 - 2}" marker-end="url(#{id}-arrow)" />
          <text class="label" x={g.x2 + 6} y={Y1 + 14}>yes: stored page</text>
        </g>

        <!-- Lane 2: rewrite results, looked up while the module rewrites. -->
        <text class="lane" x="0" y={YR + 28}>REWRITE CACHE</text>
        <g>
          <rect class="box accent" x={g.x3} y={YR} width={g.rw} height="48" rx="6" />
          <rect class="accent-bar" x={g.x3} y={YR} width="4" height="48" rx="2" />
          <text class="box-text" x={g.x3 + 12} y={YR + 21}>Rewrite results and rewritten</text>
          <text class="box-text" x={g.x3 + 12} y={YR + 37}>files; memory first, then disk</text>
          <path class="conn" d="M{g.x3 + g.rw - 60},{Y1 + 48}V{YR - 2}" marker-end="url(#{id}-arrow)" />
          <text class="label" x={g.x3 + g.rw - 52} y={YR - 44}>looks up,</text>
          <text class="label" x={g.x3 + g.rw - 52} y={YR - 28}>per resource</text>
        </g>

        <!-- Lane 3: CSS, JavaScript and image requests by their original URL. -->
        <text class="lane" x="0" y={Y3 - 12}>IN-PLACE OPTIMIZATION{#if lanes.inPlaceNote}<tspan class="lane-state" dx="12">{lanes.inPlaceNote}</tspan>{/if}</text>
        <g class:muted={!lanes.inPlace} data-part="in-place">
          <rect class="box" x="0" y={Y3} width={g.bw} height="48" rx="6" />
          <text class="box-text" x="12" y={Y3 + 21}>CSS, JavaScript or</text>
          <text class="box-text" x="12" y={Y3 + 37}>image request</text>
          <rect class="box" class:accent={lanes.inPlace} x={g.x1} y={Y3 + 4} width={g.bw} height={BH} rx="6" />
          {#if lanes.inPlace}<rect class="accent-bar" x={g.x1} y={Y3 + 4} width="4" height={BH} rx="2" />{/if}
          <text class="box-text" x={g.x1 + 12} y={Y3 + 29}>Optimized copy?</text>
          <rect class="box" x={g.x2} y={YO3} width={g.bw} height={BH} rx="6" />
          <text class="box-text" x={g.x2 + 12} y={YO3 + 25}>The origin</text>
          <path class="conn" d="M{g.bw},{Y3 + 24}H{g.x1 - 2}" marker-end="url(#{id}-arrow)" />
          <path class="conn" d="M{g.x1 + g.bw},{Y3 + 24}H{g.xs - 4}" marker-end="url(#{id}-arrow)" />
          <text class="label" x={g.x2 + 6} y={Y3 + 18}>yes: optimized, or as stored</text>
          <text class="label" x={g.xs} y={Y3 + 28}>sent</text>
          <path class="conn" d="M{g.x1 + g.bw / 2},{Y3 + 4 + BH}V{YO3 + 20}H{g.x2 - 2}" marker-end="url(#{id}-arrow)" />
          <text class="label" x={g.x1 + g.bw / 2 + 8} y={YO3 + 14}>no</text>
          <path class="conn" d="M{g.x2 + g.bw},{YO3 + 20}H{g.xs - 4}" marker-end="url(#{id}-arrow)" />
          <text class="label" x={g.xs} y={YO3 + 24}>sent</text>
        </g>
      </svg>
      <div class="kept-in" data-testid="cache-map-kept-in">
        <span class="kept-label">Kept in:</span>
        <span class="chip" class:muted={!lanes.optimizerCache} data-part="optimizer-cache">{lanes.optimizerCacheText}</span>
        {#if !lanes.optimizerCache}<span class="lane-note">{CACHE_MAP_NOT_IN_USE}</span>{/if}
        <span class="chip">The module's cache: rewrite results and rewritten files</span>
      </div>
    </div>
  {/if}

  {#key narrow}
    <details class="map-text" open={narrow} data-testid="cache-map-text">
      <summary>Read as text</summary>
      <ol id="{id}-text">
        {#each sentences as sentence (sentence)}
          <li>{sentence}</li>
        {/each}
      </ol>
    </details>
  {/key}
  {#if figuresNote}
    <p class="note map-figures">{CACHE_MAP_FIGURES_NOTE}</p>
  {/if}
</div>

<style>
  .cache-map {
    display: flex;
    flex-direction: column;
    gap: var(--ps-space-sm);
    min-width: 0;
  }

  .map-head {
    display: flex;
    align-items: baseline;
    justify-content: space-between;
    gap: var(--ps-space-md);
  }

  .map-title {
    margin: 0;
  }

  .map-caption,
  .map-figures {
    margin: 0;
    font-size: var(--ps-font-size-xs);
    color: var(--ps-text-secondary);
  }

  .map-svg {
    display: block;
    overflow: visible;
    font-size: 12px;
  }

  .lane {
    font-size: 11px;
    font-weight: 600;
    letter-spacing: 0.04em;
    fill: var(--ps-text-secondary);
  }

  .lane-state,
  .lane-note {
    font-style: italic;
    font-weight: 400;
    letter-spacing: 0;
    fill: var(--ps-text-secondary);
    color: var(--ps-text-secondary);
  }

  .box {
    fill: var(--ps-surface);
    stroke: var(--ps-border);
    stroke-width: 1;
  }

  .box.accent {
    stroke: var(--ps-primary);
    stroke-width: 2;
  }

  .accent-bar {
    fill: var(--ps-primary);
  }

  .arrow {
    fill: var(--ps-text-secondary);
  }

  .box-text {
    font-weight: 600;
    fill: var(--ps-text);
  }

  .label {
    fill: var(--ps-text-secondary);
  }

  .conn {
    fill: none;
    stroke: var(--ps-text-secondary);
    stroke-width: 1.5;
  }

  /* A muted part is a feature this server does not use: faded, never removed. */
  .muted {
    opacity: var(--ps-muted-opacity);
  }

  .kept-in {
    display: flex;
    flex-wrap: wrap;
    align-items: center;
    gap: var(--ps-space-xs) var(--ps-space-sm);
    padding-top: var(--ps-space-sm);
    border-top: 1px solid var(--ps-border-light);
    font-size: var(--ps-font-size-sm);
  }

  /* A store's name with a small square key: plain text, not a pill, so it
     never reads as a button. */
  .chip {
    display: inline-flex;
    align-items: baseline;
    gap: var(--ps-space-xs);
  }

  .chip::before {
    content: "";
    flex: none;
    width: 0.6em;
    height: 0.6em;
    border: 1px solid currentColor;
    border-radius: 2px;
  }

  .map-text ol {
    margin: var(--ps-space-sm) 0 0;
    padding-left: 1.5rem;
    font-size: var(--ps-font-size-sm);
  }

  .map-text li + li {
    margin-top: var(--ps-space-xs);
  }
</style>

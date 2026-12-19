<!--
  SPDX-License-Identifier: Apache-2.0
  Copyright (c) 2024-2026 We-Amp B.V.
-->

<script lang="ts">
  import { TERMS } from "$lib/data/terms";
  import { backendStatValue, isBackendStatNote } from "$lib/utils/backend-stats-text";
  import { usePolling } from "$lib/api/polling.svelte";
  import LoadError from "$lib/LoadError.svelte";
  import PageHeader from "$lib/PageHeader.svelte";
  import RefreshNotice from "$lib/RefreshNotice.svelte";
  import ReadFailure from "$lib/ReadFailure.svelte";
  import Tabs from "$lib/Tabs.svelte";
  import type {
    CacheEntryResponse,
    PurgeResponse,
    PurgeSetResponse,
  } from "$lib/api/types";
  import { useConsole } from "$lib/api/context";
  import {
    flattenTree,
    cacheNameText,
    formatRole,
    parseBackendStats,
    parseCacheCohorts,
    parseCacheSummary,
  } from "$lib/utils/cache-summary";
  import { formatIsoTitle, formatRelative } from "$lib/utils/format";
  import {
    PURGE_ALL_CONFIRM,
    PURGE_ALL_HINT,
    PURGE_FIELD_HINT,
    purgedText,
    purgesEntireCache,
    wildcardConfirmText,
  } from "$lib/utils/purge";
  import SnippetBlock from "$lib/SnippetBlock.svelte";
  import { detailHref, entryKeyFromAbsoluteUrl } from "$lib/utils/urls-api";

  const { api } = useConsole();

  let updatedAt = $state<number | null>(null);
  const cacheStructure = usePolling(
    () =>
      api.getCacheStructure().then((c) => {
        updatedAt = Date.now();
        return c;
      }),
    30000,
  );

  type CacheTab = "structure" | "lookup" | "purge";

  let activeTab = $state<CacheTab>("structure");

  // -- Cache Lookup state --
  let lookupUrl = $state("");
  let lookupResult = $state<CacheEntryResponse | null>(null);
  let lookupError = $state.raw<unknown>(null);
  let lookupLoading = $state(false);

  // The optimizer names an entry by path + host + scheme: split the
  // looked-up URL with the URL API; no link when it is not an absolute
  // http(s) URL.
  let lookupEntry = $derived(
    lookupResult ? entryKeyFromAbsoluteUrl(lookupResult.url || lookupUrl.trim()) : null,
  );

  async function doLookup() {
    if (!lookupUrl.trim()) return;
    lookupLoading = true;
    lookupError = null;
    lookupResult = null;
    try {
      lookupResult = await api.getCacheEntry(lookupUrl.trim());
    } catch (err) {
      lookupError = err;
    } finally {
      lookupLoading = false;
    }
  }

  // -- Purge state --
  let purgeUrl = $state("");
  /** The last purge: what was typed, when, and the module's answer. */
  let purgeDone = $state<{ text: string; at: number; result: PurgeResponse } | null>(null);
  let purgeError = $state.raw<unknown>(null);
  let purgeLoading = $state(false);

  async function purge(text: string) {
    purgeLoading = true;
    purgeError = null;
    purgeDone = null;
    try {
      const result = await api.purgeUrl(text);
      purgeDone = { text, at: Date.now(), result };
      // The list below shows the purge just made.
      if (result.success && !result.error) void fetchPurgeSet();
    } catch (err) {
      purgeError = err;
    } finally {
      purgeLoading = false;
    }
  }

  async function doPurge() {
    const text = purgeUrl.trim();
    if (!text) return;
    // A URL that ends in * purges everything: the same question as the button.
    if (purgesEntireCache(text) && !window.confirm(wildcardConfirmText(text))) return;
    await purge(text);
  }

  async function doPurgeAll() {
    if (!window.confirm(PURGE_ALL_CONFIRM)) return;
    await purge("*");
  }

  // -- Purged URLs --
  let purgeSetData = $state<PurgeSetResponse | null>(null);
  let purgeSetError = $state.raw<unknown>(null);
  let purgeSetLoading = $state(false);

  async function fetchPurgeSet() {
    purgeSetLoading = true;
    purgeSetError = null;
    try {
      purgeSetData = await api.getPurgeSet();
    } catch (err) {
      purgeSetError = err;
    } finally {
      purgeSetLoading = false;
    }
  }

  /** The option that turns purging on, in each server's syntax. */
  const PURGE_SNIPPETS = {
    apache: "ModPagespeedEnableCachePurge on",
    nginx: "pagespeed EnableCachePurge on;",
  };

  let caches = $derived.by(() => {
    const d = cacheStructure.data;
    if (!d) return null;
    if (d.caches && d.caches.length > 0) return d.caches;
    return null;
  });

  let purgeEnabled = $derived.by(() => {
    const d = cacheStructure.data;
    if (!d) return undefined;
    return d.purge_enabled;
  });

  const TABS: ReadonlyArray<{ id: CacheTab; label: string; needsPurge: boolean }> = [
    { id: "structure", label: "Cache structure", needsPurge: false },
    { id: "lookup", label: "Cache lookup", needsPurge: false },
    { id: "purge", label: "Purge", needsPurge: true },
  ];

  // The purge views are offered only where purging can work.
  let visibleTabs = $derived(TABS.filter((t) => !t.needsPurge || purgeEnabled !== false));
  let shownTab = $derived<CacheTab>(visibleTabs.some((t) => t.id === activeTab) ? activeTab : "structure");

  let backendStats = $derived.by(() => {
    const d = cacheStructure.data;
    if (!d) return "";
    return d.backend_stats ? String(d.backend_stats) : "";
  });

  let structureFallbackText = $derived.by(() => {
    const d = cacheStructure.data;
    if (!d) return "";
    if (d.caches) return ""; // Using structured display instead.
    return d.structure ??
      (d as Record<string, unknown>)?.raw ?? "";
  });

  // The purged URLs are read when the Purge tab is opened (and on their
  // Refresh button, and after a purge), from the handler -- not from an effect.
  function selectTab(tab: CacheTab) {
    activeTab = tab;
    if (tab === "purge") void fetchPurgeSet();
  }

  function toggleAutoRefresh() {
    if (cacheStructure.autoRefresh) {
      cacheStructure.stop();
    } else {
      cacheStructure.start();
    }
  }

</script>

<div class="page">
  <PageHeader
    title="Caches"
    subtitle="What this server keeps so it does not do the same work twice."
    updatedAt={updatedAt}
    refresh={{
      autoRefresh: cacheStructure.autoRefresh,
      intervalMs: 30000,
      onToggle: toggleAutoRefresh,
      onRefresh: () => cacheStructure.refresh(),
    }}
  >
    {#snippet toolbar()}
      {#if purgeEnabled !== undefined}
        <span class="badge" class:badge-tint-ok={purgeEnabled} class:badge-tint-warning={!purgeEnabled}>
          {purgeEnabled ? "Purging on" : "Purging off"}
        </span>
      {/if}
    {/snippet}
  </PageHeader>

  {#if purgeEnabled === false}
    <div class="note purge-off" data-testid="purge-disabled-note">
      <p>Purging is off. Turn it on with <code>EnableCachePurge on</code>.</p>
      <SnippetBlock id="enable-cache-purge" snippets={PURGE_SNIPPETS} />
    </div>
  {/if}

  <Tabs
    tabs={visibleTabs}
    active={shownTab}
    label="Cache views"
    idPrefix="cache"
    panelId="cache-panel"
    onselect={(id) => selectTab(id as CacheTab)}
  />

  <div class="tab-content" role="tabpanel" id="cache-panel" aria-labelledby="cache-tab-{shownTab}" tabindex="0">
    {#if shownTab === "structure"}
      <div class="section">
        {#if cacheStructure.loading}
          <p class="loading">Loading cache structure…</p>
        {:else if cacheStructure.error && !cacheStructure.data}
          <LoadError error={cacheStructure.error} noun="the cache structure" onretry={() => cacheStructure.refresh()} />
        {:else if caches}
          <RefreshNotice error={cacheStructure.error} {updatedAt} nextAt={cacheStructure.nextAt} />
          <div class="cache-list">
            {#each caches as cache}
              {@const cohorts = parseCacheCohorts(cache.summary)}
              {@const tree = cohorts ? null : parseCacheSummary(cache.summary)}
              {@const layers = tree ? flattenTree(tree) : []}
              <div class="card cache-card">
                <div class="cache-header">
                  <h2 class="card-title cache-name">{cacheNameText(cache.name)}</h2>
                  {#if cache.summary === "none"}
                    <span class="badge">Not configured</span>
                  {/if}
                </div>

                {#if cache.summary === "none"}
                  <div class="cache-body cache-empty">
                    <p>No backing store configured for this cache.</p>
                  </div>
                {:else if cohorts}
                  <!-- Property Cache: multiple cohorts -->
                  <div class="cache-body">
                    <div class="cohort-grid">
                      {#each cohorts as cohort}
                        <div class="cohort-card">
                          <div class="cohort-name">{formatRole(cohort.name)}</div>
                          <div class="layer-stack">
                            {#each cohort.layers as layer}
                              <div class="layer" style="--depth: {layer.depth}">
                                <span class="layer-kind" aria-hidden="true">{layer.kind}</span>
                                <!-- The level mark stays beside its layer's name when the row wraps. -->
                                <span class="layer-name">
                                  <span class="layer-label">{layer.label}</span>
                                  {#if layer.role}
                                    <span class="badge badge-tint-primary layer-role">{formatRole(layer.role)}</span>
                                  {/if}
                                </span>
                                {#if layer.prefix}
                                  <span class="layer-prefix">{layer.prefix}</span>
                                {/if}
                              </div>
                            {/each}
                          </div>
                        </div>
                      {/each}
                    </div>
                  </div>
                {:else if layers.length > 0}
                  <!-- Single cache pipeline -->
                  <div class="cache-body">
                    <div class="layer-stack">
                      {#each layers as layer}
                        <div class="layer" style="--depth: {layer.depth}">
                          <span class="layer-kind" aria-hidden="true">{layer.kind}</span>
                          <!-- The level mark stays beside its layer's name when the row wraps. -->
                          <span class="layer-name">
                            <span class="layer-label">{layer.label}</span>
                            {#if layer.role}
                              <span class="badge badge-tint-primary layer-role">{formatRole(layer.role)}</span>
                            {/if}
                          </span>
                          {#if layer.prefix}
                            <span class="layer-prefix">{layer.prefix}</span>
                          {/if}
                        </div>
                      {/each}
                    </div>
                  </div>
                {:else}
                  <!-- Fallback for unparseable summaries -->
                  <div class="cache-body">
                    <pre class="cache-summary-raw">{cache.summary}</pre>
                  </div>
                {/if}
              </div>
            {/each}
          </div>

          {#if backendStats}
            {@const stats = parseBackendStats(backendStats)}
            <div class="card cache-card">
              <div class="cache-header">
                <h2 class="card-title cache-name">Backend statistics</h2>
              </div>
              <div class="cache-body">
                <p class="note stats-scope" data-testid="backend-stats-scope">Some of these counters are kept by each web-server process (here, the one that answered), so they can differ from Statistics.</p>
                {#if stats.length > 0}
                  <div class="stats-grid">
                    {#each stats as stat}
                      {#if isBackendStatNote(stat.key)}
                        <p class="note stat-note">{stat.value}</p>
                      {:else}
                        <div class="stat-row">
                          <span class="stat-key">{stat.key}</span>
                          <span class="stat-value">{backendStatValue(stat.key, stat.value)}</span>
                        </div>
                      {/if}
                    {/each}
                  </div>
                {:else}
                  <pre class="cache-summary-raw">{backendStats}</pre>
                {/if}
              </div>
            </div>
          {/if}
        {:else if structureFallbackText}
          <div class="pre-wrapper">
            <pre>{structureFallbackText}</pre>
          </div>
        {:else}
          <p class="muted">No cache structure data available.</p>
        {/if}
      </div>

    {:else if shownTab === "lookup"}
      <div class="section">
        <form class="form-row" onsubmit={(e) => { e.preventDefault(); doLookup(); }}>
          <label class="form-label" for="lookup-url">URL to look up</label>
          <input
            id="lookup-url"
            type="text"
            class="form-input field"
            placeholder="https://example.com/image.jpg"
            bind:value={lookupUrl}
          />
          <button class="btn btn-primary" type="submit" disabled={lookupLoading || !lookupUrl.trim()}>
            {lookupLoading ? "Looking up…" : "Look up"}
          </button>
        </form>

        {#if lookupError}
          <div class="result-box">
            <ReadFailure title="Could not look up this URL." error={lookupError} tone="error" testid="cache-lookup-error" />
          </div>
        {/if}

        {#if lookupResult}
          <div class="notice result-box" class:notice-error={!!lookupResult.error}>
            <h2 class="notice-title result-title">Result for: <code class="lookup-url-display">{lookupResult.url || lookupUrl}</code></h2>
            {#if lookupResult.error}
              <p class="error" role="alert">{lookupResult.error}</p>
            {:else if lookupResult.value}
              <pre class="result-pre">{lookupResult.value}</pre>
            {:else}
              <p class="muted">No cache entry found for this URL.</p>
            {/if}
            {#if lookupEntry !== null}
              <p class="result-actions">
                <a href={detailHref(lookupEntry)}>Inspect in the optimizer's URL index</a>
              </p>
            {/if}
          </div>
        {/if}
      </div>

    {:else if shownTab === "purge"}
      <div class="section">
        <form class="form-row" onsubmit={(e) => { e.preventDefault(); doPurge(); }}>
          <label class="form-label" for="purge-url">URL to purge</label>
          <input
            id="purge-url"
            type="text"
            class="form-input field"
            placeholder="https://example.com/image.jpg"
            aria-describedby="purge-url-hint"
            bind:value={purgeUrl}
          />
          <span class="hint field-text" id="purge-url-hint" data-testid="purge-url-hint">{PURGE_FIELD_HINT}</span>
          <button class="btn btn-primary" type="submit" disabled={purgeLoading || !purgeUrl.trim()}>
            {purgeLoading ? "Purging…" : "Purge URL"}
          </button>
        </form>

        <div class="purge-all-row control-group">
          <button class="btn btn-danger" onclick={doPurgeAll} disabled={purgeLoading}>
            Purge entire cache
          </button>
          <span class="hint field-text" data-testid="purge-all-hint">{PURGE_ALL_HINT}</span>
        </div>

        {#if purgeError}
          <div class="result-box">
            <ReadFailure title="Could not purge." error={purgeError} tone="error" testid="purge-error" />
          </div>
        {/if}

        {#if purgeDone}
          {@const ok = purgeDone.result.success && !purgeDone.result.error}
          <div
            class="notice result-box"
            class:notice-ok={ok}
            class:notice-error={!ok}
            role={ok ? "status" : "alert"}
            data-testid="purge-result"
          >
            <p>
              {#if ok}
                {purgedText(purgeDone.text, purgeDone.at)}
              {:else}
                Could not purge.{purgeDone.result.error ? ` ${purgeDone.result.error}` : purgeDone.result.message ? ` ${purgeDone.result.message}` : ""}
              {/if}
            </p>
          </div>
        {/if}

        <section class="purged" aria-labelledby="purged-title" data-testid="purged-urls">
          <div class="section-header">
            <h2 class="card-title" id="purged-title">Purged URLs</h2>
            <button class="btn btn-secondary btn-compact" onclick={fetchPurgeSet} disabled={purgeSetLoading}>
              {purgeSetLoading ? TERMS.loading : TERMS.refresh}
            </button>
          </div>
          {#if purgeSetError}
            <ReadFailure title="Could not read the purged URLs." error={purgeSetError} tone="error" testid="purge-set-error" />
          {:else if purgeSetData}
            <p class="note" data-testid="purge-global">
              Entire cache last purged:
              {#if purgeSetData.global_invalidation_timestamp_ms}
                <time title={formatIsoTitle(purgeSetData.global_invalidation_timestamp_ms)}>{formatRelative(purgeSetData.global_invalidation_timestamp_ms, Date.now())}</time>
              {:else}
                never
              {/if}
            </p>
            {#if purgeSetData.purged && purgeSetData.purged.length > 0}
              <div class="table-frame">
                <table class="data" data-testid="purged-table">
                  <thead>
                    <tr>
                      <th scope="col">URL</th>
                      <th scope="col">Purged</th>
                    </tr>
                  </thead>
                  <tbody>
                    {#each purgeSetData.purged as row, i (i)}
                      <tr>
                        <td class="url-cell">{row.url}</td>
                        <td class="time-cell">
                          {#if row.atMs !== null}
                            <time title={formatIsoTitle(row.atMs)}>{formatRelative(row.atMs, Date.now())}</time>
                          {:else}
                            —
                          {/if}
                        </td>
                      </tr>
                    {/each}
                  </tbody>
                </table>
              </div>
            {:else}
              <p class="muted" data-testid="purged-empty">No URLs purged.</p>
            {/if}
          {:else if purgeSetLoading}
            <p class="loading">Loading purged URLs…</p>
          {/if}
        </section>
      </div>
    {/if}
  </div>
</div>

<style>
  .tab-content {
    min-height: 200px;
  }

  .section {
    display: flex;
    flex-direction: column;
    gap: var(--ps-space-md);
  }

  .section-header {
    display: flex;
    align-items: baseline;
    justify-content: space-between;
    gap: var(--ps-space-md);
  }

  .form-row {
    display: flex;
    flex-direction: column;
    gap: var(--ps-space-sm);
  }

  .form-label {
    font-size: var(--ps-font-size-sm);
    font-weight: 600;
    color: var(--ps-text);
  }

  .form-input {
    font-family: var(--ps-font-mono);
    width: 100%;
  }

  .purge-all-row {
    padding-top: var(--ps-space-sm);
    border-top: 1px solid var(--ps-border-light);
  }

  /* A sentence or two beside a control: unlike a short .field-text, it wraps on a narrow screen. */
  .hint {
    font-size: var(--ps-font-size-xs);
    white-space: normal;
  }

  .lookup-url-display {
    font-family: var(--ps-font-mono);
    font-size: var(--ps-font-size-sm);
    background: var(--ps-bg-tertiary);
    padding: 1px 4px;
    border-radius: 3px;
  }

  /* A lookup's answer is a data dump, not a message: it takes the full width. */
  .result-box {
    max-width: none;
  }

  .result-title {
    word-break: break-all;
  }

  .result-pre {
    margin: 0;
    white-space: pre-wrap;
    word-break: break-all;
    font-size: var(--ps-font-size-sm);
  }

  .result-actions {
    margin-top: var(--ps-space-sm);
  }

  /* ---- Cache cards ---- */

  /* One column on a laptop; more on a wide window. The cards flow down
     the columns and never break, so a short card is followed directly by
     the next one instead of leaving a hole beside a tall one. */
  .cache-list {
    columns: var(--ps-card-max);
    column-gap: var(--ps-space-md);
  }

  /* A card in two parts, a header band and a body: the parts carry the padding. */
  .cache-card {
    break-inside: avoid;
    margin-bottom: var(--ps-space-md);
    padding: 0;
    overflow: hidden;
  }

  .cache-header {
    display: flex;
    align-items: center;
    gap: var(--ps-space-sm);
    padding: var(--ps-space-sm) var(--ps-space-md);
    background: var(--ps-bg-tertiary);
    border-bottom: 1px solid var(--ps-border-light);
  }

  .cache-name {
    margin: 0;
    flex: 1;
  }

  .cache-body {
    padding: var(--ps-space-md);
  }

  .cache-empty {
    color: var(--ps-text-secondary);
    font-size: var(--ps-font-size-sm);
  }

  .cache-summary-raw {
    margin: 0;
    font-size: var(--ps-font-size-sm);
    line-height: 1.5;
    white-space: pre-wrap;
    word-break: break-word;
  }

  /* ---- Layer stack (pipeline visualization) ---- */

  .layer-stack {
    display: flex;
    flex-direction: column;
    gap: 0;
  }

  /* A layer's parts share a line where they fit. Where they do not (a
     narrow or zoomed window), they wrap: the statistic's name moves under
     the layer's name instead of being cut off at the card's edge. */
  .layer {
    display: flex;
    flex-wrap: wrap;
    align-items: center;
    gap: 0 var(--ps-space-sm);
    padding: var(--ps-space-sm) var(--ps-space-md);
    padding-left: calc(var(--ps-space-md) + var(--depth, 0) * var(--ps-space-lg));
    font-size: var(--ps-font-size-sm);
    border-left: 2px solid var(--ps-border-light);
    margin-left: var(--ps-space-sm);
    position: relative;
  }

  .layer::before {
    content: "";
    position: absolute;
    left: -2px;
    top: 50%;
    width: 8px;
    height: 2px;
    background: var(--ps-border);
  }

  .layer:last-child {
    border-left-color: transparent;
  }

  .layer:last-child::before {
    height: calc(50% + 1px);
    top: 0;
    width: 2px;
    background: var(--ps-border-light);
  }

  .layer:last-child::after {
    content: "";
    position: absolute;
    left: -2px;
    top: 50%;
    width: 8px;
    height: 2px;
    background: var(--ps-border);
  }

  .layer-kind {
    font-size: var(--ps-font-size-xs);
    color: var(--ps-text-secondary);
    flex-shrink: 0;
  }

  .layer-name {
    display: flex;
    align-items: center;
    gap: var(--ps-space-sm);
    min-width: 0;
  }

  .layer-label {
    min-width: 0;
    font-weight: 500;
    color: var(--ps-text);
    overflow-wrap: anywhere;
  }

  .layer-role {
    flex-shrink: 0;
  }

  .layer-prefix {
    font-size: var(--ps-font-size-xs);
    color: var(--ps-text-secondary);
    font-family: var(--ps-font-mono);
    margin-left: auto;
    min-width: 0;
    overflow-wrap: anywhere;
  }

  /* ---- Cohort grid (Property Cache) ---- */

  .cohort-grid {
    display: grid;
    grid-template-columns: repeat(auto-fit, minmax(min(100%, 22rem), 1fr));
    gap: var(--ps-space-md);
  }

  .cohort-card {
    border: 1px solid var(--ps-border-light);
    border-radius: var(--ps-border-radius);
    overflow: hidden;
  }

  .cohort-name {
    font-size: var(--ps-font-size-xs);
    font-weight: 600;
    text-transform: uppercase;
    letter-spacing: 0.05em;
    color: var(--ps-text-secondary);
    padding: var(--ps-space-xs) var(--ps-space-md);
    background: var(--ps-bg-secondary);
    border-bottom: 1px solid var(--ps-border-light);
  }

  /* ---- Stats grid (Backend Stats) ---- */

  /* A section's Scope sentence spans the grid, in the page's note style. */
  .stat-note {
    grid-column: 1 / -1;
    margin: var(--ps-space-xs) 0;
  }

  .stats-grid {
    display: grid;
    grid-template-columns: 1fr 1fr;
    gap: 0;
  }

  .stat-row {
    display: contents;
  }

  .stat-key {
    /* A path or a long label breaks instead of widening the page. */
    overflow-wrap: anywhere;
    min-width: 0;
    font-size: var(--ps-font-size-sm);
    font-weight: 500;
    color: var(--ps-text-secondary);
    padding: var(--ps-space-xs) var(--ps-space-sm);
    border-bottom: 1px solid var(--ps-border-light);
  }

  .stat-value {
    font-size: var(--ps-font-size-sm);
    font-family: var(--ps-font-mono);
    color: var(--ps-text);
    padding: var(--ps-space-xs) var(--ps-space-sm);
    border-bottom: 1px solid var(--ps-border-light);
    text-align: right;
    overflow-wrap: anywhere;
    min-width: 0;
  }

  /* ---- Existing styles ---- */

  .pre-wrapper {
    border: 1px solid var(--ps-border);
    border-radius: var(--ps-border-radius);
    overflow: auto;
    max-height: 70vh;
  }

  .pre-wrapper pre {
    padding: var(--ps-space-md);
    margin: 0;
    font-size: var(--ps-font-size-sm);
    line-height: 1.5;
    white-space: pre-wrap;
    word-break: break-word;
    background: var(--ps-bg-secondary);
  }

  .time-cell {
    white-space: nowrap;
  }

  .purged {
    display: flex;
    flex-direction: column;
    gap: var(--ps-space-sm);
  }

  .purge-off p {
    margin: 0 0 var(--ps-space-sm);
  }

  .url-cell {
    font-family: var(--ps-font-mono);
    word-break: break-all;
  }

  /* In the column forms a button keeps its own width. */
  .form-row .btn {
    align-self: flex-start;
  }

  .error {
    color: var(--ps-error);
  }

  @media (max-width: 600px) {
    .cohort-grid {
      grid-template-columns: 1fr;
    }
  }
</style>

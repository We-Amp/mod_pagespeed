<!--
  SPDX-License-Identifier: Apache-2.0
  Copyright (c) 2024-2026 We-Amp B.V.
-->

<script lang="ts">
  // The Cache page: three views of one cache. Summary says what the cache
  // answered, Purge clears a URL or the entire cache, Storage says where the
  // cache is kept. The view is in the address (?view=), so a reload or a
  // shared link opens the same one; &url= fills the Purge field.
  import { TERMS } from "$lib/data/terms";
  import { backendStatValue, isBackendStatNote } from "$lib/utils/backend-stats-text";
  import { usePolling } from "$lib/api/polling.svelte";
  import LoadError from "$lib/LoadError.svelte";
  import PageHeader from "$lib/PageHeader.svelte";
  import RefreshNotice from "$lib/RefreshNotice.svelte";
  import ReadFailure from "$lib/ReadFailure.svelte";
  import Tabs from "$lib/Tabs.svelte";
  import CacheMap from "$lib/CacheMap.svelte";
  import InspectUrlForm from "$lib/InspectUrlForm.svelte";
  import SnippetBlock from "$lib/SnippetBlock.svelte";
  import type { CacheStructureResponse, DaemonStatsResponse, HistogramJson, PurgeSetResponse } from "$lib/api/types";
  import SegmentedBar from "$lib/SegmentedBar.svelte";
  import { codeSegments, formatCount } from "$lib/utils/format";
  import { NO_OPTIMIZER_TEXT, inPlaceOn, LOOKUP_HISTOGRAMS, STORAGE_TEXT, lookupView, storageRows } from "$lib/utils/cache-storage";
  import { useConsole } from "$lib/api/context";
  import { router } from "$lib/router.svelte";
  import { replaceViewParams } from "$lib/utils/view-address";
  import {
    flattenTree,
    cacheNameText,
    formatRole,
    parseBackendStats,
    parseCacheCohorts,
    parseCacheSummary,
  } from "$lib/utils/cache-summary";
  import { formatIsoTitle, formatRelative } from "$lib/utils/format";
  import { htmlCacheMode, servesFromStore } from "$lib/utils/html-cache";
  import { optimizerAbsence } from "$lib/utils/daemon";
  import {
    PURGE_TEXT,
    perHostPurgeLine,
    purgeAllConfirm,
    purgeAllHint,
    purgeFieldHint,
    purgeReach,
    purgeResult,
    purgesEntireCache,
    wildcardConfirmText,
    type PurgeResult,
  } from "$lib/utils/purge";

  const { api, scope } = useConsole();

  type CacheView = "summary" | "purge" | "storage";
  const VIEWS: ReadonlyArray<{ id: CacheView; label: string }> = [
    { id: "summary", label: "Summary" },
    { id: "purge", label: "Purge" },
    { id: "storage", label: "Storage" },
  ];
  const viewOf = (v: string | null): CacheView => (v === "purge" || v === "storage" ? v : "summary");
  let view = $state<CacheView>(viewOf(router.params.get("view")));

  /** Whether an optimizer is configured here, and whether it answers. */
  type OptimizerState = "in-use" | "not-usable" | "none";
  async function readOptimizer(): Promise<OptimizerState> {
    try {
      await api.daemonHealth();
      return "in-use";
    } catch (err) {
      const absence = optimizerAbsence(err instanceof Error ? err : null);
      return absence === "not-configured" || absence === "module-unsupported" ? "none" : "not-usable";
    }
  }

  // Whether purging is on: read once, from the cache listing (Storage reads it on every poll anyway).
  let purgeEnabledRead: boolean | undefined = undefined;

  interface Sample {
    view: CacheView;
    optimizer: OptimizerState | null;
    structure: CacheStructureResponse | null;
    /** Storage: the optimizer's own figures, the module's counters and the lookup-time histograms. */
    daemon: DaemonStatsResponse | null;
    vars: Record<string, unknown> | null;
    histograms: HistogramJson[] | null;
  }

  // The lookup-time histograms are read once a minute, in one /histograms?names= read.
  const HISTOGRAM_EVERY_MS = 60_000;
  let histogramAt = 0;
  let histogramsRead: HistogramJson[] | null = null;
  async function readHistograms(): Promise<HistogramJson[] | null> {
    if (Date.now() - histogramAt >= HISTOGRAM_EVERY_MS) {
      histogramAt = Date.now();
      histogramsRead = await api.getHistograms(LOOKUP_HISTOGRAMS).then((h) => h.histograms ?? [], () => histogramsRead);
    }
    return histogramsRead;
  }

  /** The optimizer's statistics, and from the same answer whether it is configured and answering. */
  async function readDaemon(): Promise<{ optimizer: OptimizerState; daemon: DaemonStatsResponse | null }> {
    try {
      return { optimizer: "in-use", daemon: await api.daemonStats() };
    } catch (err) {
      const absence = optimizerAbsence(err instanceof Error ? err : null);
      return { optimizer: absence === "not-configured" || absence === "module-unsupported" ? "none" : "not-usable", daemon: null };
    }
  }

  let updatedAt = $state<number | null>(null);
  const poll = usePolling(async (): Promise<Sample> => {
    const v = view;
    let result: Sample;
    if (v === "storage") {
      const structure = await api.getCacheStructure();
      purgeEnabledRead = structure.purge_enabled;
      const [daemon, vars, histograms] = await Promise.all([
        readDaemon(),
        api.getStats().then((st) => st.variables as Record<string, unknown>, () => null),
        readHistograms(),
      ]);
      result = { view: v, optimizer: daemon.optimizer, structure, daemon: daemon.daemon, vars, histograms };
    } else {
      const optimizer = await readOptimizer();
      if (v === "purge" && purgeEnabledRead === undefined) {
        purgeEnabledRead = await api.getCacheStructure().then((c) => c.purge_enabled, () => undefined);
      }
      result = { view: v, optimizer, structure: null, daemon: null, vars: null, histograms: null };
    }
    updatedAt = Date.now();
    return result;
  }, 30000);

  let data = $derived(poll.data !== null && poll.data.view === view ? poll.data : null);
  let structure = $derived(data?.structure ?? null);
  let optimizer = $derived(poll.data?.optimizer ?? null);
  let noOptimizer = $derived(optimizer === "none");
  let purgeEnabled = $derived.by(() => {
    void poll.data;
    return purgeEnabledRead;
  });

  function selectView(id: CacheView) {
    if (id === view) return;
    view = id;
    replaceViewParams({ view: id === "summary" ? null : id, url: null });
    if (id === "purge") void fetchPurgeSet();
    poll.invalidate();
  }

  function toggleAutoRefresh() {
    if (poll.autoRefresh) poll.stop();
    else poll.start();
  }

  // -- Purge --
  let purgeUrl = $state(router.params.get("url") ?? "");
  let purgeDone = $state<PurgeResult | null>(null);
  let purgeError = $state.raw<unknown>(null);
  let purgeLoading = $state(false);

  async function purge(text: string) {
    purgeLoading = true;
    purgeError = null;
    purgeDone = null;
    try {
      const reply = await api.purgeUrl(text);
      purgeDone = purgeResult(text, Date.now(), reply, noOptimizer);
      // The list below shows the purge just made.
      if (reply.success && !reply.error) void fetchPurgeSet();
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
    if (!window.confirm(purgeAllConfirm(noOptimizer))) return;
    await purge("*");
  }

  // The configured HTML cache mode of this host, from the configuration the shell holds; null when unread.
  let hostServes = $derived(scope.configText === null ? null : servesFromStore(htmlCacheMode({ config: scope.configText })));
  let reach = $derived(purgeReach({ wholeServer: scope.isGlobal, noOptimizer, hostServes }));

  // -- Purged URLs: read when the page opens, when Purge is opened, after a purge and on their Refresh button --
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
  void fetchPurgeSet();

  /** The option that turns purging on, in each server's syntax. */
  const PURGE_SNIPPETS = {
    apache: "ModPagespeedEnableCachePurge on",
    nginx: "pagespeed EnableCachePurge on;",
  };

  // -- Storage --
  let inPlace = $derived(inPlaceOn(scope.configText));
  let storeRows = $derived(
    structure === null
      ? []
      : storageRows({
          optimizer: data?.daemon?.cache ? { entries: data.daemon.cache.entries ?? null, sizeBytes: data.daemon.cache.size_bytes ?? null } : null,
          noOptimizer,
          files: structure.cache_files ?? [],
          backend: structure.backend_stats ? String(structure.backend_stats) : "",
          configText: scope.configText,
          publicByConfig: scope.publicByConfig,
        }),
  );
  let anyWrapped = $derived((structure?.cache_files ?? []).some((f) => (f.write_buffer_wraps ?? 0) > 0));
  let lookups = $derived(data?.vars ? lookupView(data.vars, data.histograms) : null);
  const LOOKUP_PART: Record<string, string> = { memory: "part-1", disk: "part-2", neither: "part-4" };
  let caches = $derived(structure?.caches && structure.caches.length > 0 ? structure.caches : null);
  let backendStats = $derived(structure?.backend_stats ? String(structure.backend_stats) : "");
  let structureFallbackText = $derived.by(() => {
    if (!structure || structure.caches) return "";
    return structure.structure ?? (structure as Record<string, unknown>)?.raw ?? "";
  });
</script>

{#snippet lastPurge(testid: string)}
  <p class="note" data-testid={testid}>
    Entire cache last purged:
    {#if purgeSetData?.global_invalidation_timestamp_ms}
      <time title={formatIsoTitle(purgeSetData.global_invalidation_timestamp_ms)}>{formatRelative(purgeSetData.global_invalidation_timestamp_ms, Date.now())}</time>.
    {:else}
      never.
    {/if}
  </p>
{/snippet}

<div class="page">
  <PageHeader
    title="Cache"
    subtitle="What this server keeps so it does not do the same work twice."
    updatedAt={updatedAt}
    refresh={{
      autoRefresh: poll.autoRefresh,
      intervalMs: 30000,
      onToggle: toggleAutoRefresh,
      onRefresh: () => {
        if (view === "purge") void fetchPurgeSet();
        return poll.refresh();
      },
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

  <Tabs
    tabs={VIEWS}
    active={view}
    label="Cache views"
    idPrefix="cache"
    panelId="cache-panel"
    onselect={(id) => selectView(id as CacheView)}
  />

  <div class="tab-content" role="tabpanel" id="cache-panel" aria-labelledby="cache-tab-{view}" tabindex="0">
    {#if view === "summary"}
      <div class="section" data-testid="cache-summary">
        {#if purgeSetData}
          {@render lastPurge("cache-last-purge")}
        {/if}
        <section class="card">
          <CacheMap id="cache-summary-map" />
        </section>
        <section class="card" aria-labelledby="cache-inspect-heading">
          <h2 class="card-title" id="cache-inspect-heading">Inspect a URL</h2>
          <p class="note">See what the cache holds for one URL: its stored page, its optimized files and the module's rewrite results.</p>
          <InspectUrlForm />
        </section>
      </div>

    {:else if view === "purge"}
      <div class="section" data-testid="cache-purge">
        {#if purgeEnabled === false}
          <div class="note purge-off" data-testid="purge-disabled-note">
            <p>Purging is off. Turn it on with <code>EnableCachePurge on</code>.</p>
            <SnippetBlock id="enable-cache-purge" snippets={PURGE_SNIPPETS} />
          </div>
        {/if}

        <section class="card" aria-labelledby="purge-reach-heading" data-testid="purge-reach">
          <h2 class="card-title" id="purge-reach-heading">{PURGE_TEXT.reachTitle}</h2>
          {#each reach as line (line)}
            <p class="reach-line">{line}</p>
          {/each}
        </section>

        {#if purgeEnabled !== false}
          <section class="card" aria-labelledby="purge-url-heading">
            <h2 class="card-title" id="purge-url-heading">Purge a URL</h2>
            {#if !scope.isGlobal && scope.host}
              <p class="note" data-testid="purge-per-host">{perHostPurgeLine(scope.host)}</p>
            {/if}
            <form class="form-row" onsubmit={(e) => { e.preventDefault(); doPurge(); }}>
              <label class="form-label" for="purge-url">URL to purge</label>
              <input
                id="purge-url"
                type="text"
                class="form-input field"
                placeholder="https://www.example.com/page"
                aria-describedby="purge-url-hint"
                bind:value={purgeUrl}
              />
              <span class="hint field-text" id="purge-url-hint" data-testid="purge-url-hint">{purgeFieldHint(scope.isGlobal)}</span>
              <button class="btn btn-primary" type="submit" disabled={purgeLoading || !purgeUrl.trim()}>
                {purgeLoading ? "Purging…" : "Purge URL"}
              </button>
            </form>

            {#if purgeError}
              <div class="result-box">
                <ReadFailure title="Could not purge." error={purgeError} tone="error" testid="purge-error" />
              </div>
            {/if}

            {#if purgeDone}
              <div
                class="notice result-box"
                class:notice-ok={purgeDone.ok}
                class:notice-error={!purgeDone.ok}
                role={purgeDone.ok ? "status" : "alert"}
                data-testid="purge-result"
              >
                <p>{purgeDone.text}</p>
              </div>
            {/if}
            <p class="note" data-testid="purge-list-note">{PURGE_TEXT.urlListNote}</p>
          </section>

          {#if scope.isGlobal}
            <section class="card purge-all" aria-labelledby="purge-all-heading">
              <h2 class="card-title" id="purge-all-heading">Entire cache</h2>
              <div class="control-group">
                <button class="btn btn-danger" onclick={doPurgeAll} disabled={purgeLoading}>
                  Purge entire cache
                </button>
              </div>
              <p class="hint" data-testid="purge-all-hint">{purgeAllHint(noOptimizer)}</p>
            </section>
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
              {@render lastPurge("purge-global")}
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
        {/if}
      </div>

    {:else}
      <div class="section" data-testid="cache-storage">
        {#if structure !== null}
          <section class="card" aria-labelledby="storage-heading" data-testid="storage-where">
            <div class="card-headline">
              <h2 class="card-title" id="storage-heading">{STORAGE_TEXT.title}</h2>
              <span class="window" data-testid="storage-scope">Whole server</span>
            </div>
            {#if noOptimizer}
              <p class="note" data-testid="storage-no-optimizer">{NO_OPTIMIZER_TEXT.line}{inPlace ? ` ${NO_OPTIMIZER_TEXT.inPlace}` : ""}</p>
            {/if}
            <div class="table-frame">
              <table class="data-inline card-table storage-table" data-testid="storage-table">
                <caption class="visually-hidden">{STORAGE_TEXT.title}</caption>
                <thead>
                  <tr>{#each STORAGE_TEXT.columns as c, i (c)}<th scope="col" class:num={i === 2 || i === 3}>{c}</th>{/each}</tr>
                </thead>
                <tbody>
                  {#each storeRows as row, i (i)}
                    <tr data-store={row.id}>
                      <th scope="row">{row.store}{#if row.storeNote}<span class="row-note">{row.storeNote}</span>{/if}</th>
                      <td data-label={STORAGE_TEXT.columns[1]}>{row.holds}</td>
                      <td class="num" data-label={STORAGE_TEXT.columns[2]}>{row.size}</td>
                      <td class="num" data-label={STORAGE_TEXT.columns[3]}>{row.entries}</td>
                      <td data-label={STORAGE_TEXT.columns[4]} data-testid={row.id === "module" ? "cache-wraps" : undefined}>{row.overwrites}</td>
                      <td data-label={STORAGE_TEXT.columns[5]}>{#each codeSegments(row.sizedBy) as seg, k (k)}{#if seg.code}<code>{seg.text}</code>{:else}{seg.text}{/if}{/each}</td>
                    </tr>
                  {/each}
                </tbody>
              </table>
            </div>
            {#if anyWrapped}<p class="note" data-testid="storage-wrapped-note">{STORAGE_TEXT.wrappedNote}</p>{/if}
            {#if !noOptimizer}
              <p class="note">{STORAGE_TEXT.footOptimizer}</p>
              <p class="note">{STORAGE_TEXT.footSized}</p>
            {/if}
          </section>
        {/if}

        {#if lookups !== null}
          <section class="card" aria-labelledby="lookups-heading" data-testid="storage-lookups">
            <h2 class="card-title" id="lookups-heading">{STORAGE_TEXT.lookupsTitle}</h2>
            <p class="note">{STORAGE_TEXT.lookupsHead(lookups.total)}</p>
            <SegmentedBar
              parts={lookups.steps.map((st) => ({ key: st.id, label: st.step, count: st.lookups, cls: LOOKUP_PART[st.id] }))}
              label={STORAGE_TEXT.lookupsTitle}
              describedby="lookups-table"
              testid="storage-lookups-bar"
            />
            <div class="table-frame">
              <table class="data-inline card-table" id="lookups-table" data-testid="storage-lookups-table">
                <caption class="visually-hidden">{STORAGE_TEXT.lookupsTitle}</caption>
                <thead>
                  <tr>{#each STORAGE_TEXT.lookupColumns as c, i (c)}<th scope="col" class:num={i > 0 && i < 4}>{c}</th>{/each}</tr>
                </thead>
                <tbody>
                  {#each lookups.steps as st (st.id)}
                    <tr data-step={st.id}>
                      <th scope="row"><span class="split-swatch {LOOKUP_PART[st.id]}" aria-hidden="true"></span>{st.step}</th>
                      <td class="num" data-label={STORAGE_TEXT.lookupColumns[1]}>{#if st.asked !== null}{formatCount(st.asked)}{#if st.id === "disk"}<span class="row-note">{STORAGE_TEXT.diskAsked}</span>{/if}{/if}</td>
                      <td class="num" data-label={STORAGE_TEXT.lookupColumns[2]}>{formatCount(st.lookups)}</td>
                      <td class="num" data-label={STORAGE_TEXT.lookupColumns[3]}>{st.share}</td>
                      <td data-label={STORAGE_TEXT.lookupColumns[4]}>{#if st.timeLinks}<a href="#/histograms">{st.time}</a>{:else}{st.time}{/if}</td>
                    </tr>
                  {/each}
                </tbody>
              </table>
            </div>
            <p class="note">{STORAGE_TEXT.lookupsNote}</p>
            <p class="note" data-testid="storage-per-thousand">{lookups.perThousand}</p>
          </section>
        {/if}

        <h2 class="section-title">Structure</h2>
      <div class="section">
        {#if poll.loading}
          <p class="loading">Loading cache structure…</p>
        {:else if poll.error && !structure}
          <LoadError error={poll.error} noun="the cache structure" onretry={() => poll.refresh()} />
        {:else if caches}
          <RefreshNotice error={poll.error} {updatedAt} nextAt={poll.nextAt} />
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
            <details class="card cache-card raw-counters" data-testid="cache-raw-counters">
              <summary class="cache-header">
                <h2 class="card-title cache-name">Raw counters</h2>
              </summary>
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
            </details>
          {/if}
        {:else if structureFallbackText}
          <div class="pre-wrapper">
            <pre>{structureFallbackText}</pre>
          </div>
        {:else}
          <p class="muted">No cache structure data available.</p>
        {/if}
      </div>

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

  .card-headline {
    display: flex;
    flex-wrap: wrap;
    align-items: baseline;
    justify-content: space-between;
    gap: var(--ps-space-sm);
  }

  .window {
    font-size: var(--ps-font-size-xs);
    color: var(--ps-text-secondary);
  }

  .row-note {
    display: block;
    font-size: var(--ps-font-size-xs);
    font-weight: 400;
    color: var(--ps-text-secondary);
    overflow-wrap: anywhere;
  }

  .split-swatch {
    display: inline-block;
    width: 0.75em;
    height: 0.75em;
    margin-right: var(--ps-space-xs);
    border-radius: 2px;
    vertical-align: baseline;
  }

  .raw-counters > summary {
    cursor: pointer;
  }

  .reach-line {
    margin: 0 0 var(--ps-space-sm);
    max-width: 72ch;
  }

  /* A sentence or two beside a control: unlike a short .field-text, it wraps on a narrow screen. */
  .hint {
    font-size: var(--ps-font-size-xs);
    white-space: normal;
  }

  /* A lookup's answer is a data dump, not a message: it takes the full width. */
  .result-box {
    max-width: none;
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

  @media (max-width: 600px) {
    .cohort-grid {
      grid-template-columns: 1fr;
    }
  }
</style>

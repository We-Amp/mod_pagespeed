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
  import { NO_OPTIMIZER_TEXT, inPlaceOn, LOOKUP_HISTOGRAMS, STORAGE_TEXT, lookupView, memoryNotUsable, optionalCache, storageRows } from "$lib/utils/cache-storage";
  import { useConsole } from "$lib/api/context";
  import { router } from "$lib/router.svelte";
  import { normaliseViewParam, replaceViewParams } from "$lib/utils/view-address";
  import {
    flattenTree,
    cacheNameText,
    formatRole,
    parseBackendStats,
    parseCacheCohorts,
    parseCacheSummary,
  } from "$lib/utils/cache-summary";
  import { formatIsoTitle, formatRelative } from "$lib/utils/format";
  import { htmlCacheBreakerView, htmlCacheMode, servesFromStore } from "$lib/utils/html-cache";
  import {
    SUMMARY_TEXT as sum,
    deadlineText,
    filesRow,
    htmlRow,
    htmlRowSentence,
    inPlaceRow,
    inPlaceRowSentence,
  } from "$lib/utils/cache-answered";
  import { lookupMissList, notEligibleList, notStoredList, topFix } from "$lib/utils/html-cache-outcomes";
  import { holdingBack, reasonHref, TUNING } from "$lib/utils/not-optimized";
  import { optimizerAbsence } from "$lib/utils/daemon";
  import {
    PURGE_TEXT,
    lastPurge as lastPurgeOf,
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
  import {
    ENTIRE_REFUSED,
    PURGE_BLOCK_TEXT as blockText,
    flushFileText,
    purgeBadge,
    purgeCommand,
    purgeOffer,
    purgeRefusal,
    type PurgeListing,
  } from "$lib/utils/purge-block";
  import { configAnswered } from "$lib/utils/config-scope";
  import { reportedServerType } from "$lib/utils/dialect";
  import CopyButton from "$lib/CopyButton.svelte";
  import CopyText from "$lib/CopyText.svelte";
  import { HIDDEN_QUERY_NOTE } from "$lib/utils/public-reader";

  const { api, scope } = useConsole();

  type CacheView = "summary" | "purge" | "storage";
  const VIEWS: ReadonlyArray<{ id: CacheView; label: string }> = [
    { id: "summary", label: "Summary" },
    { id: "purge", label: "Purge" },
    { id: "storage", label: "Storage" },
  ];
  const viewOf = (v: string | null): CacheView => (v === "purge" || v === "storage" ? v : "summary");
  const linkedView = viewOf(router.params.get("view"));
  let view = $state<CacheView>(linkedView);
  normaliseViewParam("view", router.params.get("view"), linkedView === "summary" ? null : linkedView);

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

  // Whether purging is on, and what blocks it: read once, from the cache listing (Storage reads it on every poll anyway).
  let purgeListingRead: PurgeListing | undefined = undefined;
  // The last read of it failed, and it is still not known.
  let purgeStateError: unknown = null;

  interface Sample {
    view: CacheView;
    optimizer: OptimizerState | null;
    structure: CacheStructureResponse | null;
    /** Storage: the optimizer's own figures, the module's counters and the lookup-time histograms. */
    daemon: DaemonStatsResponse | null;
    vars: Record<string, unknown> | null;
    histograms: HistogramJson[] | null;
    /** Summary: the breaker leaf's answer, when it was read. */
    breaker?: { leaf: boolean; view: ReturnType<typeof htmlCacheBreakerView> } | null;
    statsAt?: number;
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
      purgeListingRead = structure;
      purgeStateError = null;
      const [daemon, vars, histograms] = await Promise.all([
        readDaemon(),
        api.getStats().then((st) => st.variables as Record<string, unknown>, () => null),
        readHistograms(),
      ]);
      result = { view: v, optimizer: daemon.optimizer, structure, daemon: daemon.daemon, vars, histograms };
    } else if (v === "summary") {
      const [optimizer, stats] = await Promise.all([readOptimizer(), api.getStats()]);
      // The breaker, by the configured mode alone; a server without the leaf, or a failed read, has none.
      const breaker = servesFromStore(configuredMode)
        ? await api.getHtmlCacheBreaker().then((b) => ({ leaf: b.available === true, view: htmlCacheBreakerView(b) }), () => null)
        : null;
      result = {
        view: v,
        optimizer,
        structure: null,
        daemon: null,
        vars: stats.variables as Record<string, unknown>,
        histograms: null,
        breaker,
        statsAt: typeof stats.timestamp_ms === "number" ? stats.timestamp_ms : Date.now(),
      };
    } else {
      // The configuration says whether the console is public: known before any control is drawn.
      const [optimizer] = await Promise.all([readOptimizer(), configAnswered(scope)]);
      if (v === "purge" && purgeListingRead?.purge_enabled === undefined) {
        try {
          purgeListingRead = await api.getCacheStructure();
          purgeStateError = null;
        } catch (err) {
          purgeStateError = err;
        }
      }
      // The module's counters, for the time of its last cache.flush purge only.
      const vars = await api.getStats().then((st) => st.variables as Record<string, unknown>, () => null);
      result = { view: v, optimizer, structure: null, daemon: null, vars, histograms: null };
    }
    updatedAt = Date.now();
    return result;
  }, 30000);

  let data = $derived(poll.data !== null && poll.data.view === view ? poll.data : null);
  let structure = $derived(data?.structure ?? null);
  let optimizer = $derived(poll.data?.optimizer ?? null);
  let noOptimizer = $derived(optimizer === "none");
  let purgeListing = $derived.by(() => {
    void poll.data;
    return purgeListingRead;
  });
  let purgeEnabled = $derived(purgeListing?.purge_enabled);
  let purgeReadError = $derived.by(() => {
    void poll.data;
    return purgeListingRead?.purge_enabled === undefined ? purgeStateError : null;
  });
  // The Purge view draws its texts and controls only once both are known: whether purging is on, and whether an
  // optimizer is configured (its wording differs).
  let purgeKnown = $derived(purgeEnabled !== undefined && optimizer !== null);
  let badge = $derived(purgeListing === undefined || purgeEnabled === undefined ? null : purgeBadge(purgeListing));
  // Which purges this console offers, and the way that works on the server where it offers none.
  let offer = $derived(purgeOffer(purgeListing ?? {}, scope.publicByConfig));
  let entireBlocked = $derived(offer.all !== null);
  let flushText = $derived(purgeListing === undefined ? null : flushFileText(purgeListing, scope.configText));
  let publicReason = $derived(purgeListing?.purge_blocked === "public_console" ? blockText.publicRefused : blockText.publicNotOffered);
  let commandAddress = $derived({
    protocol: window.location.protocol,
    host: window.location.host,
    basePath: api.basePath,
    // Known from the same answer as the configuration text.
    iis: scope.configText !== null && reportedServerType() === "iis",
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
      const refusal = purgeRefusal(err);
      if (refusal !== null) purgeDone = { text: refusal, ok: false };
      else purgeError = err;
    } finally {
      purgeLoading = false;
    }
  }

  async function doPurge() {
    const text = purgeUrl.trim();
    if (!text) return;
    // A URL that ends in * purges everything: not asked for where that is blocked.
    if (scope.isGlobal && entireBlocked && purgesEntireCache(text)) {
      purgeError = null;
      purgeDone = { text: ENTIRE_REFUSED, ok: false };
      return;
    }
    // The same question as the button.
    if (purgesEntireCache(text) && !window.confirm(wildcardConfirmText(text))) return;
    await purge(text);
  }

  async function doPurgeAll() {
    if (!window.confirm(purgeAllConfirm(noOptimizer))) return;
    await purge("*");
  }

  // The configured HTML cache mode of this host, from the configuration the shell holds; null when unread.
  let hostServes = $derived(scope.configText === null ? null : servesFromStore(htmlCacheMode({ config: scope.configText })));
  let reach = $derived(purgeReach({ wholeServer: scope.isGlobal, noOptimizer, hostServes, entireBlocked }));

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
    iis: "pagespeed EnableCachePurge on",
  };

  // -- Summary --
  // The configured HTML cache mode, from the configuration the shell holds; null when unread.
  let configuredMode = $derived(scope.configText === null ? null : htmlCacheMode({ config: scope.configText }));
  let vars = $derived(data?.vars ?? null);
  let deadline = $derived(vars !== null ? deadlineText(vars) : null);
  let lastPurged = $derived(lastPurgeOf(purgeSetData?.global_invalidation_timestamp_ms, vars?.cache_flush_timestamp_ms, vars !== null));
  let html = $derived(
    vars === null || optimizer === null
      ? null
      : htmlRow({
          vars,
          optimizer,
          mode: configuredMode,
          wholeServer: scope.isGlobal,
          breakerLeaf: data?.breaker?.leaf ?? false,
          breakerTrippedAtMs: data?.breaker?.view ? data.breaker.view.sinceMs : undefined,
        }),
  );
  let ipro = $derived(vars === null || optimizer === null ? null : inPlaceRow(vars, optimizer));
  let files = $derived(vars === null ? null : filesRow(vars));
  let htmlInUse = $derived(html !== null && (html.kind === "rate" || html.kind === "count" || (html.kind === "text" && !html.muted)));
  let mapInUse = $derived({ htmlCache: htmlInUse, optimizer: optimizer !== "none", inPlace: inPlaceOn(scope.configText) });
  // "What to change": a line only as a finding with its figure.
  let htmlFix = $derived(
    vars === null || html === null || html.kind === "absent" ? null : topFix([notEligibleList(vars), notStoredList(vars), lookupMissList(vars)]),
  );
  let holding = $derived(vars === null ? null : holdingBack(vars, data?.statsAt));
  let perHostOff = $derived(!scope.isGlobal && scope.config?.perHostStatistics === false);

  // -- Storage --
  let inPlace = $derived(mapInUse.inPlace);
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
  let notUsable = $derived(data?.vars && structure?.backend_stats ? memoryNotUsable(data.vars, String(structure.backend_stats)) : null);
  const LOOKUP_PART: Record<string, string> = { memory: "part-1", disk: "part-2", neither: "part-4" };
  let caches = $derived(structure?.caches && structure.caches.length > 0 ? structure.caches : null);
  let backendStats = $derived(structure?.backend_stats ? String(structure.backend_stats) : "");
  let structureFallbackText = $derived.by(() => {
    if (!structure || structure.caches) return "";
    return structure.structure ?? (structure as Record<string, unknown>)?.raw ?? "";
  });
</script>

<!-- A row's sentence on a phone card: the link above already names the
     feature, so the name is said only to a screen reader. -->
{#snippet rowSentence(sentence: string, name: string)}
  {#if sentence.startsWith(`${name}: `)}
    <span class="row-sentence"><span class="visually-hidden">{name}: </span>{sentence.slice(name.length + 2).replace(/^./, (c) => c.toUpperCase())}</span>
  {:else}
    <span class="row-sentence">{sentence}</span>
  {/if}
{/snippet}

<!-- A command to run on the server, with Copy. -->
{#snippet serverCommand(what: "url" | "all", testid: string)}
  <p class="command-line">
    <code data-testid={testid}>{purgeCommand(commandAddress, what)}</code>
    <CopyButton text={purgeCommand(commandAddress, what)} testid="{testid}-copy" />
  </p>
{/snippet}

{#snippet flushFile()}
  {#if flushText !== null}<p class="note" data-testid="purge-flush-file"><CopyText text={flushText} /></p>{/if}
{/snippet}

{#snippet lastPurge(testid: string)}
  <!-- Until the statistics answer, "never" is not known: no line. -->
  {#if lastPurged.known}
  <p class="note" data-testid={testid}>
    {lastPurged.label}
    {#if lastPurged.atMs !== null}
      <time title={formatIsoTitle(lastPurged.atMs)}>{formatRelative(lastPurged.atMs, Date.now())}</time>{lastPurged.how}.
    {:else}
      never.
    {/if}
  </p>
  {/if}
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
      {#if badge !== null}
        <span class="badge" class:badge-tint-ok={badge.ok} class:badge-tint-warning={!badge.ok} data-testid="purge-state">
          {badge.text}
        </span>
      {:else}
        <!-- Not known yet: the badge's place is kept, so the tabs do not move when it arrives. -->
        <span class="badge purge-state-slot" aria-hidden="true">&nbsp;</span>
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
        <section class="card" aria-labelledby="answered-heading" data-testid="cache-answered" data-window={sum.window} data-source="module">
          <div class="card-headline">
            <h2 class="card-title" id="answered-heading">{sum.title}</h2>
            <span class="window">{sum.window}</span>
          </div>
          {#if poll.loading && vars === null}
            <p class="loading">{TERMS.loading}</p>
          {:else if poll.error && vars === null}
            <LoadError error={poll.error} noun="the cache figures" onretry={() => poll.refresh()} />
          {:else if vars !== null && html !== null && ipro !== null && files !== null}
            <RefreshNotice error={poll.error} {updatedAt} nextAt={poll.nextAt} />
            <div class="table-frame answered-frame">
              <table class="data-inline card-table answered-table" data-testid="cache-answered-table">
                <caption class="visually-hidden">{sum.title}</caption>
                <thead>
                  <tr>{#each sum.columns as c (c)}<th scope="col">{c}</th>{/each}</tr>
                </thead>
                {#if optimizer === "none"}
                  <tbody>
                    <tr>
                      <td colspan="3" class="state-line" data-testid="cache-no-optimizer">{sum.noOptimizer}{inPlace ? ` ${sum.noOptimizerInPlace}` : ""}</td>
                    </tr>
                  </tbody>
                {:else if html.kind !== "absent" || ipro.kind !== "absent"}
                  <tbody data-group="optimizer">
                    <tr class="group-head"><th scope="rowgroup" colspan="3" data-testid="cache-group-head">{sum.optimizerHead}</th></tr>
                    {#if html.kind !== "absent"}
                      {@const sentence = htmlRowSentence(html)}
                      <tr data-feature="html-cache" class:muted-row={html.kind === "text" && html.muted}>
                        <th scope="row">
                          <a href="#/html-cache" data-testid="cache-html-link">{sum.htmlName}</a>
                          <span class="row-note">{sum.htmlLine}</span>
                          {#if sentence}{@render rowSentence(sentence, sum.htmlName)}{/if}
                        </th>
                        {#if html.kind === "rate"}
                          <td class="figure-cell"><strong class="figure" data-testid="cache-pages-served">{html.percent}</strong><span class="row-note figure-name">{TERMS.pagesServedFromCache}</span></td>
                          <td class="base-cell">{html.base}{#if html.lookups}<span class="row-note"><a href="#/html-cache" data-testid="cache-html-hit-rate">{html.lookups}</a></span>{/if}</td>
                        {:else}
                          <td colspan="2" class="state-line" data-testid="cache-pages-served">{html.text}{#if html.kind === "text" && html.seeWhy}{" "}<a href="#/html-cache">{sum.seeWhy}</a>{/if}</td>
                        {/if}
                      </tr>
                    {/if}
                    {#if ipro.kind !== "absent"}
                      {@const sentence = inPlaceRowSentence(ipro)}
                      <tr data-feature="in-place" class:muted-row={ipro.kind === "text" && ipro.muted}>
                        <th scope="row">
                          <a href="#/savings">{sum.inPlaceName}</a>
                          <span class="row-note">{sum.inPlaceLine}</span>
                          {#if sentence}{@render rowSentence(sentence, sum.inPlaceName)}{/if}
                        </th>
                        {#if ipro.kind === "rate"}
                          <td class="figure-cell"><strong class="figure" data-testid="cache-files-served">{ipro.percent}</strong><span class="row-note figure-name">{TERMS.filesServedFromCache}</span></td>
                          <td class="base-cell">{ipro.base}<span class="row-note" data-testid="cache-files-split">{ipro.split}</span></td>
                        {:else}
                          <td colspan="2" class="state-line" data-testid="cache-files-served">{ipro.text}</td>
                        {/if}
                      </tr>
                    {/if}
                  </tbody>
                {/if}
                <tbody data-group="module">
                  <tr class="group-head"><th scope="rowgroup" colspan="3" data-testid="cache-group-head">{sum.moduleHead}</th></tr>
                  <tr data-feature="rewritten-files">
                    <th scope="row"><a href="#/caches?view=storage">{sum.filesName}</a></th>
                    {#if files.kind === "rate"}
                      <td class="figure-cell"><strong class="figure" data-testid="cache-files-fresh">{files.percent}</strong><span class="row-note figure-name">{sum.filesFigure}</span></td>
                      <td class="base-cell">{files.base}</td>
                    {:else}
                      <td colspan="2" class="state-line" data-testid="cache-files-fresh">{files.text}</td>
                    {/if}
                  </tr>
                </tbody>
              </table>
            </div>
            <div class="answered-notes" data-testid="cache-answered-notes">
              <p class="note">{sum.notes.units}</p>
              <p class="note">{sum.notes.rewritten}</p>
              {#if deadline !== null}<p class="note" data-testid="cache-missed-deadline">{deadline}</p>{/if}
              {#if ipro.kind !== "absent"}<p class="note">{sum.notes.inPlace}</p>{/if}
              <p class="note">{sum.notes.restart}{scope.isGlobal && html.kind !== "absent" ? ` ${sum.notes.allHosts}` : ""}</p>
              {#if perHostOff}<p class="note" data-testid="cache-per-host-off">{sum.notes.perHostOff}</p>{/if}
            </div>
          {/if}
        </section>

        <section class="card">
          <CacheMap id="cache-summary-map" inUse={optimizer === null ? undefined : mapInUse} figuresNote />
        </section>

        <section class="card" aria-labelledby="cache-inspect-heading">
          <h2 class="card-title" id="cache-inspect-heading">{sum.inspectTitle}</h2>
          <InspectUrlForm />
        </section>

        {#if htmlFix !== null || holding !== null}
          <section class="card" aria-labelledby="cache-change-heading" data-testid="cache-what-to-change">
            <h2 class="card-title" id="cache-change-heading">{sum.changeTitle}</h2>
            <ul class="change-list">
              {#if htmlFix !== null}
                <li data-testid="cache-change-html">
                  {sum.htmlName}: {htmlFix.row.label}, {formatCount(htmlFix.row.count)} {htmlFix.list.countLabel.toLowerCase()}.
                  <a href="#/html-cache">{sum.seeWhy}</a>
                </li>
              {/if}
              {#if holding !== null}
                <li data-testid="cache-change-holding">{TUNING.label} {holding.text} <a href={reasonHref(holding.reason)}>{TUNING.link}</a></li>
              {/if}
            </ul>
          </section>
        {/if}

        <details class="card kept" data-testid="cache-kept">
          <summary><h2 class="card-title">{sum.keptTitle}</h2></summary>
          <dl>
            {#each sum.kept as [term, text] (term)}
              <dt>{term}</dt>
              <dd>{text}</dd>
            {/each}
          </dl>
        </details>
      </div>

    {:else if view === "purge"}
      <div class="section" data-testid="cache-purge">
        {#if !purgeKnown}
          {#if purgeReadError}
            <LoadError error={purgeReadError} noun="whether purging is on" onretry={() => poll.refresh()} />
          {:else}
            <p class="loading" data-testid="purge-checking">{PURGE_TEXT.checking}</p>
          {/if}
        {:else}
        {#if purgeEnabled === false}
          <div class="note purge-off" data-testid="purge-disabled-note">
            <p>Purging is off. Turn it on with <code>EnableCachePurge on</code>.</p>
            <SnippetBlock id="enable-cache-purge" snippets={PURGE_SNIPPETS} />
            {@render flushFile()}
          </div>
        {:else if offer.one === "setting"}
          <div class="note purge-off" data-testid="purge-blocked-note">
            <p><CopyText text={blockText.blocked} /></p>
            {@render flushFile()}
          </div>
        {/if}

        {#if purgeEnabled === false || offer.one === null}
        <section class="card" aria-labelledby="purge-reach-heading" data-testid="purge-reach">
          <h2 class="card-title" id="purge-reach-heading">{PURGE_TEXT.reachTitle}</h2>
          {#each reach as line (line)}
            <p class="reach-line">{line}</p>
          {/each}
        </section>
        {/if}

        {#if purgeEnabled === true}
          {#if offer.one === "public"}
          <section class="card" aria-labelledby="purge-server-heading" data-testid="purge-on-server">
            <h2 class="card-title" id="purge-server-heading">Purge a URL</h2>
            <p class="reach-line"><CopyText text={publicReason} /></p>
            <p class="reach-line">{blockText.runOne}</p>
            {@render serverCommand("url", "purge-command")}
            <p class="note">{blockText.runNote}</p>
          </section>
          {:else if offer.one === null}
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
              <span class="hint field-text" id="purge-url-hint" data-testid="purge-url-hint">{purgeFieldHint(scope.isGlobal, entireBlocked)}</span>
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
          {/if}

          {#if scope.isGlobal && offer.one !== "setting"}
            <section class="card purge-all" aria-labelledby="purge-all-heading" data-testid="purge-all">
              <h2 class="card-title" id="purge-all-heading">Entire cache</h2>
              {#if offer.all === "setting"}
              <p class="reach-line"><CopyText text={blockText.allBlocked} /></p>
              {@render flushFile()}
              {:else if offer.all === "public"}
              <p class="reach-line">{blockText.runAll}</p>
              {@render serverCommand("all", "purge-all-command")}
              {@render flushFile()}
              {:else}
              <div class="control-group">
                <button class="btn btn-danger" onclick={doPurgeAll} disabled={purgeLoading}>
                  Purge entire cache
                </button>
              </div>
              <p class="hint" data-testid="purge-all-hint">{purgeAllHint(noOptimizer)}</p>
              {/if}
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
                {#if purgeSetData.query_values_hidden}
                  <p class="note" data-testid="purged-query-hidden">{HIDDEN_QUERY_NOTE}</p>
                {/if}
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
                      <th scope="row" data-holds={row.holds}>{row.store}{#if row.storeNote}<span class="row-note">{row.storeNote}</span>{/if}</th>
                      <td data-label={STORAGE_TEXT.columns[1]}><span class="cell-value">{row.holds}</span></td>
                      <td class="num" data-label={STORAGE_TEXT.columns[2]}><span class="cell-value">{row.size}</span></td>
                      <td class="num" data-label={STORAGE_TEXT.columns[3]}><span class="cell-value">{row.entries}</span></td>
                      <td data-label={STORAGE_TEXT.columns[4]} data-testid={row.id === "module" ? "cache-wraps" : undefined}><span class="cell-value">{row.overwrites}</span></td>
                      <td data-label={STORAGE_TEXT.columns[5]}><span class="cell-value">{#each codeSegments(row.sizedBy) as seg, k (k)}{#if seg.code}<code>{seg.text}</code>{:else}{seg.text}{/if}{/each}</span></td>
                    </tr>
                  {/each}
                </tbody>
              </table>
            </div>
            {#if anyWrapped}<p class="note" data-testid="storage-wrapped-note">{STORAGE_TEXT.wrappedNote}</p>{/if}
            {#if !noOptimizer}
              <p class="note">{STORAGE_TEXT.footOptimizer}</p>
              {#if (structure.cache_files ?? []).length > 0}<p class="note" data-testid="storage-sized-note">{STORAGE_TEXT.footSized}</p>{/if}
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
              <table class="data-inline card-table lookups-table" id="lookups-table" data-testid="storage-lookups-table">
                <caption class="visually-hidden">{STORAGE_TEXT.lookupsTitle}</caption>
                <thead>
                  <tr>{#each STORAGE_TEXT.lookupColumns as c, i (c)}<th scope="col" class:num={i > 0 && i < 4}>{c}</th>{/each}</tr>
                </thead>
                <tbody>
                  {#each lookups.steps as st (st.id)}
                    <tr data-step={st.id}>
                      <th scope="row"><span class="split-swatch {LOOKUP_PART[st.id]}" aria-hidden="true"></span>{st.step}</th>
                      <td class="num" data-label={STORAGE_TEXT.lookupColumns[1]}><span class="cell-value">{#if st.asked !== null}{formatCount(st.asked)}{#if st.id === "disk"}<span class="row-note">{STORAGE_TEXT.diskAsked}</span>{/if}{/if}</span></td>
                      <td class="num" data-label={STORAGE_TEXT.lookupColumns[2]}><span class="cell-value">{formatCount(st.lookups)}</span></td>
                      <td class="num" data-label={STORAGE_TEXT.lookupColumns[3]}><span class="cell-value">{st.share}</span></td>
                      <td data-label={STORAGE_TEXT.lookupColumns[4]}><span class="cell-value">{#if st.timeLinks}<a href="#/histograms">{st.time}</a>{:else}{st.time}{/if}</span></td>
                    </tr>
                  {/each}
                </tbody>
              </table>
            </div>
            <p class="note">{STORAGE_TEXT.lookupsNote}</p>
            <p class="note" data-testid="storage-per-thousand">{lookups.perThousand}</p>
            {#if notUsable !== null}<p class="note" data-testid="storage-not-usable">{STORAGE_TEXT.notUsable(notUsable.count, notUsable.exact)}</p>{/if}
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
          <!-- The caches' internal layering is for a support case, not the first read: closed by default. -->
          <details class="structure" data-testid="cache-structure">
          <summary>{STORAGE_TEXT.structureSummary(caches.length)}</summary>
          <div class="cache-list">
            {#each caches as cache}
              {@const cohorts = parseCacheCohorts(cache.summary)}
              {@const tree = cohorts ? null : parseCacheSummary(cache.summary)}
              {@const layers = tree ? flattenTree(tree) : []}
              <div class="card cache-card">
                <div class="cache-header">
                  <h2 class="card-title cache-name">{cacheNameText(cache.name)}</h2>
                  {#if cache.summary === "none"}
                    <span class="badge">{optionalCache(cache.name) ? "Not in use" : "Not configured"}</span>
                  {/if}
                </div>

                {#if cache.summary === "none"}
                  <div class="cache-body cache-empty">
                    <p>{optionalCache(cache.name) ? STORAGE_TEXT.fileChecksUnused : "No backing store configured for this cache."}</p>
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
          </details>

          {#if backendStats}
            {@const stats = parseBackendStats(backendStats)}
            <details class="card cache-card raw-counters" data-testid="cache-raw-counters">
              <summary class="cache-header">
                <h2 class="card-title cache-name">Raw counters</h2>
              </summary>
              <div class="cache-body">
                <p class="note stats-scope" data-testid="backend-stats-scope">The cache files' counters are kept by each web-server process (here, the one that answered), so they can differ from Statistics. The shared-memory cache's are shared by every process.</p>
                {#if stats.length > 0}
                  <table class="data-inline stats-grid">
                    <tbody>
                      {#each stats as stat}
                        {#if isBackendStatNote(stat.key)}
                          <tr><td colspan="2" class="note stat-note">{stat.value}</td></tr>
                        {:else}
                          <tr>
                            <th scope="row" class="stat-key">{stat.key}</th>
                            <td class="num stat-value">{backendStatValue(stat.key, stat.value)}</td>
                          </tr>
                        {/if}
                      {/each}
                    </tbody>
                  </table>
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

  /* Sentences in cells: they wrap, and the table takes the card's width. */
  .storage-table,
  .answered-table {
    width: 100%;
  }

  .storage-table td,
  .answered-table td {
    white-space: normal;
  }

  .storage-table tbody th {
    min-width: 10rem;
  }

  .storage-table td:nth-child(2) {
    min-width: 14rem;
  }

  .storage-table td.num {
    white-space: nowrap;
  }

  /* A lookup step is one line: "1. Memory". */
  .lookups-table tbody th {
    white-space: nowrap;
  }

  /* Between a phone and a wide screen the six columns do not fit: what a
     store holds moves under its name (the same text, from the row's own
     attribute) and its column goes, so "Sized by" keeps its room. */
  @media (min-width: 641px) and (max-width: 1199px) {
    .storage-table thead th:nth-child(2),
    .storage-table td:nth-child(2) {
      display: none;
    }

    /* A size and its configured size may take two lines here. */
    .storage-table td.num {
      white-space: normal;
    }

    .storage-table tbody th::after {
      content: attr(data-holds);
      display: block;
      font-weight: 400;
      font-size: var(--ps-font-size-xs);
      color: var(--ps-text-secondary);
    }
  }

  .answered-table tbody th[scope="row"] {
    max-width: 28rem;
  }

  /* Kept in the header while whether purging is on is not known: the same height, nothing to see or hear. */
  .purge-state-slot {
    visibility: hidden;
  }

  .answered-table .group-head th {
    font-size: var(--ps-font-size-xs);
    font-weight: 600;
    color: var(--ps-text-secondary);
    text-transform: none;
  }

  .figure {
    font-size: var(--ps-font-size-lg, 1.25rem);
    font-variant-numeric: tabular-nums;
  }

  .muted-row,
  .state-line {
    color: var(--ps-text-secondary);
  }

  /* A row's sentence leads its phone card; on a wide screen the row says it in its cells. */
  .row-sentence {
    position: absolute;
    width: 1px;
    height: 1px;
    overflow: hidden;
    clip: rect(0 0 0 0);
    white-space: nowrap;
  }

  @media (max-width: 640px) {
    /* A phone card: the feature's name, line and sentence stack; a cell's note goes under its value. */
    .answered-table tbody th[scope="row"],
    .answered-table .group-head th {
      display: block;
      max-width: none;
    }

    .answered-table tbody tr.group-head:nth-child(n) {
      border: none;
      background: none;
      margin-bottom: 0;
    }

    /* The card already frames the table: no second box between the card
       and its row cards. */
    .answered-frame {
      border: none;
      border-radius: 0;
      overflow: visible;
    }

    .answered-table td {
      flex-wrap: wrap;
    }

    .answered-table td .row-note {
      flex-basis: 100%;
    }

    /* A card prints the figure's own name beside its value, never a column head. */
    .answered-table td::before {
      content: none;
    }

    .answered-table td.figure-cell .figure-name {
      order: -1;
      flex: 1 1 0;
      min-width: 0;
      font-size: var(--ps-font-size-sm);
      color: var(--ps-text-secondary);
    }

    /* Storage and lookups: the card fits the screen. The store's name and its path stack, each value takes
       the room beside its label and wraps inside it. */
    .storage-table tbody th,
    .storage-table td:nth-child(2) {
      min-width: 0;
    }

    .storage-table td.num {
      white-space: normal;
    }

    .storage-table tbody th,
    .lookups-table tbody th {
      display: block;
    }

    .storage-table .cell-value,
    .lookups-table .cell-value {
      min-width: 0;
      text-align: right;
      overflow-wrap: anywhere;
    }

    .row-sentence {
      position: static;
      width: auto;
      height: auto;
      overflow: visible;
      clip: auto;
      white-space: normal;
      display: block;
      font-weight: 600;
    }
  }

  .answered-notes > p,
  /* The bullets sit inside the card, not on its border. */
  .change-list {
    margin: var(--ps-space-xs) 0 0;
    padding-inline-start: 1.25rem;
  }

  .kept > summary {
    cursor: pointer;
  }

  .kept > summary h2 {
    display: inline;
  }

  .kept dt {
    font-weight: 600;
    margin-top: var(--ps-space-sm);
  }

  .kept dd {
    margin: 0;
    max-width: 72ch;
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

  /* A cache is a plain card: its title, then its layers. */
  .cache-card {
    break-inside: avoid;
    margin-bottom: var(--ps-space-md);
  }

  .cache-header {
    display: flex;
    align-items: baseline;
    gap: var(--ps-space-sm);
  }

  .cache-name {
    flex: 1;
  }

  .raw-counters:not([open]) .cache-name {
    margin-bottom: 0;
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
    border-left: 2px solid var(--ps-border);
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
    background: var(--ps-border);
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
    padding: var(--ps-space-sm) var(--ps-space-md) 0;
  }

  /* ---- Stats grid (Backend Stats) ---- */

  /* A section's Scope sentence spans the grid, in the page's note style. */
  .stat-note {
    padding-top: var(--ps-space-sm);
    white-space: normal;
  }

  /* A long counter name breaks instead of widening the page. */
  .stat-key {
    overflow-wrap: anywhere;
    color: var(--ps-text-secondary);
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

  .command-line {
    display: flex;
    flex-wrap: wrap;
    align-items: center;
    gap: var(--ps-space-sm);
    margin: 0;
  }

  .command-line code {
    word-break: break-word;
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

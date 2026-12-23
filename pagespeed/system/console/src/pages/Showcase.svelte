<!--
  SPDX-License-Identifier: Apache-2.0
  Copyright (c) 2024-2026 We-Amp B.V.
-->

<script lang="ts">
  // The visitor view: where a public console opens. One sentence on what
  // the product does, the Overview's figures with their bases, from
  // the module's own statistics on one clock (on a per-host console, the
  // host's own), the module's led by the statistics log's last 24 hours
  // while its figure since the start is young, and, on a click, one image from this server's cache before
  // and after. No control here changes anything; the full console is one
  // link away.
  import { usePolling } from "$lib/api/polling.svelte";
  import { useConsole } from "$lib/api/context";
  import { PRODUCT_NAME, WEBSITE } from "$lib/data/product-facts-console";
  import PageHeader from "$lib/PageHeader.svelte";
  import QueuedImage from "$lib/QueuedImage.svelte";
  import StatTile from "$lib/StatTile.svelte";
  import LoadError from "$lib/LoadError.svelte";
  import RefreshNotice from "$lib/RefreshNotice.svelte";
  import { TERMS } from "$lib/data/terms";
  import type { CacheEntryKey } from "$lib/api/types";
  import { knownPerVhostScope } from "$lib/utils/config-scope";
  import { createLimiter, PREVIEW_CONCURRENCY } from "$lib/utils/image-queue";
  import { num } from "$lib/alerts";
  import { moduleSummary, overviewScopeLine, timeBase, variablesOf } from "$lib/utils/overview";
  import { startedWord } from "$lib/utils/since";
  import { optimizedCopyHitRate } from "$lib/utils/savings";
  import { formatCount, formatName } from "$lib/utils/format";
  import { heldBackBy } from "$lib/utils/not-optimized";
  import {
    SHOWCASE_SENTENCE,
    SHOWCASE_TITLE,
    bestImagePair,
    EXAMPLE_MIN_BYTES,
    exampleFrom,
    imageCandidates,
    largeEnough,
    keepPair,
    pairCaptions,
    readKeptPair,
    SHOWCASE_HISTOGRAMS,
    showcaseFigures,
    type ImagePair,
  } from "$lib/utils/showcase";
  import { toVariantRows } from "$lib/utils/url-detail";
  import { liveTailVars, withLiveSample } from "$lib/utils/delivered";
  import { recentPeriods } from "$lib/utils/ledger";
  import { htmlCacheAnswered } from "$lib/utils/cache-answered";
  import { latencySamples, type LatencySamples } from "$lib/utils/html-cache-latency";
  import { cacheHeadlineWindow, headlineWindow, loggedDay, pagesProcessed } from "$lib/utils/headline-window";
  import { mostlyOf } from "$lib/utils/module-host-savings";
  import { HostSplitState, RecentLogState } from "$lib/recent-reads.svelte";
  import { detailHref, URLS_READ_SIZE } from "$lib/utils/urls-api";
  import type { StatsResponse } from "$lib/api/types";

  const { api, scope } = useConsole();

  let lastModule = $state<StatsResponse | null>(null);
  let sampleAt = $state<number | null>(null);

  // The image: one read of the URL index and one of a URL's copies, only on
  // the visitor's click (the optimizer walks its cache to list a URL's
  // copies, so an open page never costs it that by itself). What was found
  // is kept in the tab for an hour, so a reload or a return from the full
  // console does not read again. Whole-server consoles only: the index is
  // not served to a per-host console.
  function storage(): Storage | undefined {
    try {
      return window.sessionStorage;
    } catch {
      return undefined;
    }
  }
  const kept = readKeptPair(storage(), api.basePath, Date.now());
  let pairKey = $state<CacheEntryKey | null>(kept?.key ?? null);
  let pair = $state<ImagePair | null>(kept?.pair ?? null);
  // "idle": not asked; "reading"; "none": asked, nothing to show; "shown".
  let pairState = $state<"idle" | "reading" | "none" | "shown">(kept === undefined ? "idle" : kept === null ? "none" : "shown");
  async function readPair(): Promise<void> {
    if (pairState !== "idle") return;
    pairState = "reading";
    try {
      const index = await api.daemonCacheUrls(0, URLS_READ_SIZE);
      // One URL's copies at a time, up to EXAMPLE_TRIES, until one with a large original.
      const tried: Array<{ key: CacheEntryKey; pair: ImagePair | null }> = [];
      for (const key of imageCandidates(index?.urls)) {
        const p = bestImagePair(toVariantRows(await api.daemonCacheAlternates(key)));
        tried.push({ key, pair: p });
        if (p !== null && largeEnough(p)) break;
      }
      const found = exampleFrom(tried);
      keepPair(storage(), api.basePath, Date.now(), found);
      if (found === null) {
        pairState = "none";
        return;
      }
      pairKey = found.key;
      pair = found.pair;
      pairState = "shown";
    } catch {
      // A failed or busy read: the button stays, for another try.
      pairState = "idle";
    }
  }
  let wholeServer = $derived(scope.isGlobal && !knownPerVhostScope(scope.config, scope.isGlobal));

  // The statistics log's last 24 hours, read as Overview reads it (when the
  // page opens, then at most every 15 minutes): the module's figure leads
  // with them while its figure since the start is young.
  const logState = new RecentLogState((range, names) => api.getGraphs(range, names));
  // How quickly the HTML cache answered: two histograms, read where the cache
  // served pages, at most every five minutes. A read that fails leaves the
  // line out, or as it was.
  const LATENCY_REFETCH_MS = 5 * 60_000;
  let htmlLatency = $state.raw<LatencySamples | undefined>(undefined);
  let latencyReadAt = 0;
  async function readLatency(): Promise<void> {
    if (Date.now() - latencyReadAt < LATENCY_REFETCH_MS) return;
    latencyReadAt = Date.now();
    try {
      htmlLatency = latencySamples(await api.getHistograms(SHOWCASE_HISTOGRAMS));
    } catch {
      // Without them the tile gives the share alone.
    }
  }
  const hostSplit = new HostSplitState(() => api.getSavingsByHost());

  const poll = usePolling(
    () =>
      api.getStats().then((stats) => {
        lastModule = stats;
        sampleAt = Date.now();
        // Not awaited: the figures do not wait for the log or the split.
        logState.read();
        if (htmlCacheAnswered(variablesOf(stats)).served > 0) void readLatency();
        // The module's saving by host, whole-server console only, at most one read a minute.
        if (scope.isGlobal) hostSplit.read(moduleSummary(variablesOf(stats)).delivered);
        return stats;
      }),
    15000,
  );

  let vars = $derived(lastModule ? variablesOf(lastModule) : null);
  let moduleStart = $derived.by(() => {
    const v = vars === null ? undefined : num(vars, "process_start_ms");
    return v !== undefined && v > 0 ? v : null;
  });
  // A console's log is of the same scope as its counters, on a per-host console too (liveTailVars).
  let recentLog = $derived(withLiveSample(logState.view, liveTailVars(logState.view, vars, scope.isGlobal), sampleAt));
  let recent = $derived(logState.readAt > 0 ? recentPeriods(recentLog, Math.max(logState.readAt, sampleAt ?? 0)) : null);
  // What holds savings back, named where little was saved.
  let heldBy = $derived.by(() => {
    const held = heldBackBy(vars, sampleAt ?? undefined);
    return held === null ? null : `${held.reason.label} (${formatCount(held.count)})`;
  });
  let figures = $derived.by(() => {
    if (vars === null) return [];
    // Overview's summary and time base, so the view states what Overview's tiles do.
    const summary = moduleSummary(vars);
    const base = timeBase("module", moduleStart, sampleAt ?? 0, startedWord(vars));
    const window = headlineWindow(summary.delivered, moduleStart, sampleAt ?? 0, loggedDay(recent?.periods), !logState.settled, undefined, pagesProcessed(vars), heldBy);
    return showcaseFigures({
      window,
      cacheWindow: cacheHeadlineWindow(summary.cacheDelivered, window, moduleStart, sampleAt ?? 0, recent?.periods, !logState.settled),
      // Named so that one site does not pass for the server, as on Overview.
      mostly: scope.isGlobal ? mostlyOf(hostSplit.split, summary.delivered) : null,
      module: summary.delivered,
      optimizerCache: summary.cacheDelivered,
      cacheAnswers: summary.servedByOptimizer,
      served: optimizedCopyHitRate(vars),
      inPlaceRequests: summary.inPlaceRequests,
      htmlCache: htmlCacheAnswered(vars),
      htmlLatency,
      warming: base.warming,
      since: base.text,
    });
  });

  const sentence = (line: string) => (line.endsWith(".") ? line : `${line}.`);
  const limiter = createLimiter(PREVIEW_CONCURRENCY);
  const shown = (key: CacheEntryKey) => `${key.scheme}://${key.host}${key.url}`;
</script>

<div class="page">
  <PageHeader title={SHOWCASE_TITLE} />
  <p class="showcase-sentence" data-testid="showcase-sentence">{SHOWCASE_SENTENCE}</p>
  <p class="note" data-testid="showcase-scope">
    {sentence(overviewScopeLine(scope.isGlobal, scope.config))}
    <a href="#/overview" data-testid="showcase-operator">Operator view</a> ·
    <a href={WEBSITE} target="_blank" rel="noopener noreferrer" data-testid="showcase-product">About {PRODUCT_NAME}</a>
  </p>

  {#if vars === null && poll.error}
    <LoadError error={poll.error} noun="the module's statistics" onretry={() => poll.refresh()} />
  {:else if vars === null}
    <p class="loading">{TERMS.loading}</p>
  {:else if figures.length > 0}
    <!-- A later read that fails leaves the figures up, and says how old they are. -->
    <RefreshNotice error={poll.error} updatedAt={sampleAt} nextAt={poll.nextAt} />
    <div class="showcase-figures" data-testid="showcase-figures">
      {#each figures as f (f.key)}
        <StatTile testid="showcase-figure-{f.key}" label={f.label} value={f.value} state={f.state === true}>
          <p class="stat-tile-context">{f.detail}</p>
          {#if f.note}<p class="stat-tile-context" data-testid="showcase-figure-{f.key}-note">{f.note}</p>{/if}
        </StatTile>
      {/each}
    </div>
  {:else}
    <p class="note" data-testid="showcase-no-figures">Nothing counted yet since the web server started or reloaded.</p>
  {/if}

  {#if wholeServer && pairState !== "shown"}
    <section class="card showcase-pair" data-testid="showcase-pair-ask" aria-labelledby="showcase-pair-ask-heading">
      <h2 class="card-title" id="showcase-pair-ask-heading">One image from this server's cache</h2>
      {#if pairState === "none"}
        <p class="note" data-testid="showcase-pair-none">The cache holds no image with a smaller copy to show.</p>
      {:else}
        <p class="note">An original and its optimized copy, read from the cache when you ask.</p>
        <button type="button" class="btn btn-secondary" disabled={pairState === "reading"} onclick={() => void readPair()} data-testid="showcase-pair-show">
          {pairState === "reading" ? "Reading the cache…" : "Show a before-and-after example"}
        </button>
      {/if}
    </section>
  {/if}

  {#if pair !== null && pairKey !== null}
    <section class="card showcase-pair" data-testid="showcase-pair" aria-labelledby="showcase-pair-heading">
      <h2 class="card-title" id="showcase-pair-heading">One image from this server's cache</h2>
      <!-- Only the first page of the index is read and only a few images are tried (each try walks the
           optimizer's cache), so the image is not claimed to be the largest or the one that saved most. -->
      <p class="note" data-testid="showcase-pair-note">
        <a class="url-text" href={detailHref(pairKey)} data-testid="showcase-pair-url">{shown(pairKey)}</a>: {largeEnough(pair)
          ? `an image in the cache of ${EXAMPLE_MIN_BYTES / 1024} KB or more`
          : "an image in the cache"}, beside one of its optimized copies (a WebP or JPEG copy where there is one).
      </p>
      <div class="pair-images">
        <figure>
          <QueuedImage src={api.daemonCacheContentUrl(pairKey, pair.beforeId)} alt={`Original of ${shown(pairKey)}`} {limiter} probe={() => api.daemonCacheContentStatus(pairKey!, pair!.beforeId)} imgClass="pair-image" />
          <figcaption data-testid="showcase-pair-before">{pairCaptions(pair).before}</figcaption>
        </figure>
        <figure>
          <QueuedImage src={api.daemonCacheContentUrl(pairKey, pair.afterId)} alt={`Optimized ${formatName(pair.format)} copy of ${shown(pairKey)}`} {limiter} probe={() => api.daemonCacheContentStatus(pairKey!, pair!.afterId)} imgClass="pair-image" />
          <figcaption data-testid="showcase-pair-after">{pairCaptions(pair).after}</figcaption>
        </figure>
      </div>
    </section>
  {/if}
</div>

<style>
  .showcase-sentence {
    max-width: 60ch;
    margin: 0 0 var(--ps-space-sm);
    font-size: var(--ps-font-size-lg);
  }

  .showcase-figures {
    display: grid;
    grid-template-columns: repeat(auto-fit, minmax(14rem, 1fr));
    gap: var(--ps-space-md);
    margin: var(--ps-space-md) 0;
  }

  .showcase-pair .url-text {
    overflow-wrap: anywhere;
  }

  .pair-images {
    display: grid;
    grid-template-columns: repeat(auto-fit, minmax(12rem, 1fr));
    gap: var(--ps-space-md);
  }

  figure {
    margin: 0;
    min-width: 0;
  }

  figcaption {
    margin-top: var(--ps-space-xs);
    font-size: var(--ps-font-size-sm);
    color: var(--ps-text-secondary);
  }

  .pair-images :global(.pair-image) {
    display: block;
    max-width: 100%;
    max-height: 24rem;
    height: auto;
    object-fit: contain;
  }
</style>

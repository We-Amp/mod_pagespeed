<!--
  SPDX-License-Identifier: Apache-2.0
  Copyright (c) 2024-2026 We-Amp B.V.
-->

<script lang="ts">
  // The HTML cache page, from the module's own counters (html-cache.ts holds
  // the arithmetic and the wording). It is reached from the Cache page, which
  // the sidebar marks while it is open. The mode is read from the
  // configuration once; until that read succeeds it is inferred, and a failed
  // read is tried again only after a growing wait, not on every poll.
  import { usePolling } from "$lib/api/polling.svelte";
  import { routes } from "$lib/router.svelte";
  import { useConsole } from "$lib/api/context";
  import PageHeader from "$lib/PageHeader.svelte";
  import RefreshNotice from "$lib/RefreshNotice.svelte";
  import LoadError from "$lib/LoadError.svelte";
  import { formatCount } from "$lib/utils/format";
  import { DOCS } from "$lib/data/product-facts-console";
  import {
    HTML_CACHE_TEXT as text,
    HTML_CACHE_PAGE_TEXT as page,
    allHtmlCacheCounters,
    htmlCacheLead,
    htmlCacheStop,
    counterValueText,
    servedSplitAgrees,
    settingRows,
    HTML_CACHE_BREAKER_TEXT as breakerText,
    configRetryDelayMs,
    htmlCacheBreakerView,
    htmlCacheGaps,
    htmlCacheMode,
    htmlCacheServeUnavailable,
    htmlCacheSettings,
    htmlCacheVariantsOnly,
    htmlCacheView,
    graceText,
    isRearmRefusal,
    markdownRateText,
    rearmMessage,
    type HtmlCacheBreakerView,
    type HtmlCacheGaps,
    servesFromStore,
    requirementShown,
    type HtmlCacheMode,
    type HtmlCacheSettings,
  } from "$lib/utils/html-cache";
  import {
    BAND_COUNT_MIN,
    HTML_CACHE_HISTOGRAMS,
    HTML_CACHE_LATENCY_TEXT as latencyText,
    advanceWindow,
    LATENCY_HISTOGRAMS,
    shareUnder,
    latencySamples,
    latencySinceMs,
    latencySinceText,
    latencySnapshot,
    windowSamples,
    type LatencySample,
    type LatencySamples,
    type LatencySnapshot,
  } from "$lib/utils/html-cache-latency";
  import {
    OUTCOME_TEXT as o,
    UNDER_MIN_PAGES,
    baseText,
    classRows,
    hitRate,
    lookupMissList,
    notEligibleList,
    notGetPages,
    notStoredList,
    outcomeCounts,
    outcomeParts,
    outcomeTotal,
    share,
    shareText,
    storeParts,
    topFix,
  } from "$lib/utils/html-cache-outcomes";
  import { SIGNED_CARD_COUNTS_APART, signatureNote, signaturesChecked } from "$lib/utils/agent-traffic";
  import { formatClock, formatIsoTitle, formatShares, formatSpan } from "$lib/utils/format";
  import HtmlCacheLatencyCard from "$lib/HtmlCacheLatencyCard.svelte";
  import SegmentedBar from "$lib/SegmentedBar.svelte";
  import RankedBars from "$lib/RankedBars.svelte";
  import FlowDiagram, { FLOW_MAX_WIDTH, FLOW_MIN_WIDTH } from "$lib/FlowDiagram.svelte";
  import { FLOW_TEXT as flowText, flowTextLines, htmlFlowSpec, pageSourceParts, timingCell, timingRows } from "$lib/utils/html-cache-flow";
  import { DEFINITIONS, TERMS } from "$lib/data/terms";
  import StatTile from "$lib/StatTile.svelte";
  import { scrollRegion } from "$lib/utils/scroll-region";
  import SignedAgentsCard from "$lib/SignedAgentsCard.svelte";
  import { signerBreakdownView, signersSeen, type SignerBreakdownView } from "$lib/utils/web-bot-auth-signers";
  import { ApiError } from "$lib/api/client";

  const { api, scope } = useConsole();
  // The histograms are read once a minute, inside the statistics poll, in
  // one /histograms?names= read of the page's own histograms.
  const HISTOGRAM_EVERY_MS = 60_000;
  interface HistogramRead {
    at: number;
    all: Map<string, LatencySample>;
    /** Since the window's first read; null until there are two reads. */
    window: Map<string, LatencySample> | null;
    windowSpanS: number;
    reset: boolean;
    /** The last read failed: the figures are from the read before. */
    stale: boolean;
  }
  let histograms: HistogramRead | null = null;
  let histogramAt = 0;
  let history: LatencySnapshot[] = [];
  async function readHistograms(sinceMs: number | null) {
    const at = Date.now();
    histogramAt = at;
    try {
      const response = await api.getHistograms(HTML_CACHE_HISTOGRAMS);
      const current = latencySnapshot(response, at, sinceMs);
      const state = advanceWindow(history, current);
      history = state.history;
      histograms = {
        at,
        all: latencySamples(response),
        // After a restart the window is empty until the next read.
        window: state.reset ? new Map() : state.base === null ? null : (windowSamples(state.base, current) ?? new Map()),
        windowSpanS: state.base === null ? 0 : (at - state.base.at) / 1000,
        reset: state.reset,
        stale: false,
      };
    } catch {
      if (histograms) histograms = { ...histograms, stale: true };
    }
  }
  let configText: string | null = null;
  let mode: HtmlCacheMode = null;
  let settings: HtmlCacheSettings | null = null;
  let configFailures = 0;
  let configRetryAt = 0;
  // daemon_html_serve_unavailable at the previous poll: it only grows, so a
  // rise between two polls is what says serving is blocked now.
  let previousServeUnavailable: number | null = null;
  // The same for daemon_html_serve_cached_html_unavailable (library below 1.15).
  let previousVariantsOnly: number | null = null;
  // The signer breakdown, read with the statistics. A module without the
  // page (404) is not asked again; a failed read keeps the last answer.
  let signers: SignerBreakdownView | null = null;
  let signersAbsent = false;
  async function readSigners(): Promise<SignerBreakdownView | null> {
    if (signersAbsent) return null;
    try {
      signers = signerBreakdownView(await api.getWebBotAuthSigners());
    } catch (e) {
      if (e instanceof ApiError && e.status === 404) {
        signersAbsent = true;
        signers = null;
      }
    }
    return signers;
  }
  // The way back: the page the sidebar marks while this one is open.
  const parent = routes.find((r) => r.path === "#/caches");
  let updatedAt = $state<number | null>(null);
  const poll = usePolling(async () => {
    const result = await sample();
    updatedAt = Date.now();
    return result;
  }, 15_000);
  function toggleAutoRefresh() {
    if (poll.autoRefresh) {
      poll.stop();
    } else {
      poll.start();
    }
  }
  async function sample() {
    if (mode === null && Date.now() >= configRetryAt) {
      const config = await api.getConfig().then((c) => c, () => null);
      configText = config ? (config.effective_config ?? config.config ?? null) : null;
      mode = htmlCacheMode(config);
      settings = htmlCacheSettings(config);
      if (mode === null) {
        configFailures += 1;
        configRetryAt = Date.now() + configRetryDelayMs(configFailures);
      }
    }
    const stats = await api.getStats();
    const variables = stats.variables;
    const result = htmlCacheView(variables, mode, previousServeUnavailable, previousVariantsOnly, settings);
    previousServeUnavailable = htmlCacheServeUnavailable(variables);
    previousVariantsOnly = htmlCacheVariantsOnly(variables);
    // The circuit breaker, by the configured mode alone (not by what the
    // counters show yet); a server without the leaf, or a failed read, shows
    // no breaker section.
    const breaker = servesFromStore(mode)
      ? await api.getHtmlCacheBreaker().then(htmlCacheBreakerView, () => null)
      : null;
    // A module without the latency histograms has no since stamp: no read.
    const latencySince = latencySinceMs(variables);
    if (latencySince !== undefined && Date.now() - histogramAt >= HISTOGRAM_EVERY_MS) await readHistograms(latencySince);
    return {
      result,
      breaker,
      gaps: htmlCacheGaps(variables, stats.timestamp_ms ?? Date.now()),
      latencySince,
      counters: allHtmlCacheCounters(variables),
      variables,
      histograms: latencySince === undefined ? null : histograms,
      signed: signaturesChecked(configText, variables as Record<string, number>),
      signers: await readSigners(),
    };
  }
  const view = $derived(poll.data?.result);
  // The Markdown hit rate and the grace window's serves: the module counts them, the page says them in a line each.
  const markdownRate = $derived(view && "markdownUnconditional" in view ? markdownRateText(view.markdownUnconditional) : null);
  const grace = $derived(view && "graceRefresh" in view ? graceText(view) : null);
  // The time range of every figure built from the histograms.
  let range: "all" | "window" = $state("all");
  const hist = $derived(poll.data?.histograms ?? null);
  const samples: LatencySamples | null = $derived(hist === null ? null : range === "all" ? hist.all : hist.window);
  const outcomes = $derived(samples === null ? null : outcomeCounts(samples));
  const sinceText = $derived(hist === null ? null : latencySinceText(poll.data?.latencySince, hist.at));
  const windowText = $derived(
    range === "all"
      ? sinceText === null
        ? latencyText.sinceUnknown
        : `${latencyText.since} ${sinceText}.`
      : hist?.reset
        ? latencyText.windowReset
        : hist?.window === null
          ? latencyText.windowWaiting
          : `${latencyText.windowSpan} ${formatSpan(hist?.windowSpanS ?? 0)}.`,
  );
  const vars = $derived(poll.data?.variables ?? {});
  const reportOnly = $derived(view?.mode === "report-only");
  const lists = $derived(view ? [notEligibleList(vars, reportOnly), notStoredList(vars), lookupMissList(vars)] : []);
  const notGet = $derived(notGetPages(vars));
  // The tiles' toggle covers the histogram figures; the counters' figures
  // (tiles 3 and 4, the lists) stay since the web server started, and say so.
  const windowed = $derived(hist !== null && hist !== undefined && range !== "all");
  const fix = $derived(topFix(lists));
  const store = $derived(storeParts(vars, reportOnly));
  // The same figure the latency card leads with. A sample of exactly 100 ms
  // lies in the bucket above the edge, so the share is of pages under 100 ms.
  const fastShare = $derived(samples ? shareUnder([samples.get(LATENCY_HISTOGRAMS.servedAgent), samples.get(LATENCY_HISTOGRAMS.servedOther)], 100_000) : null);
  // The same span the window line names ("over the last 1 min"), so the card and its text version say one thing.
  const recentWindow = $derived(
    hist && !hist.reset && hist.window !== null && (hist.windowSpanS ?? 0) > 0 ? `over the last ${formatSpan(hist.windowSpanS)}` : "over the last few minutes",
  );
  const rangeWindow = $derived(range === "all" ? (sinceText === null ? "since the web server started or reloaded" : `since ${sinceText}`) : recentWindow);
  const signedSeen = $derived(((vars.daemon_html_agent_class_c1 as number) ?? 0) > 0 || (view?.servedHtmlC1 ?? 0) > 0);
  const agentsLabel = $derived(signedSeen ? o.agentsWithSigned : o.agents);
  const sigNote = $derived(signatureNote(poll.data?.signed ?? null, scope.isGlobal));
  // The width of the flow's container: the flow from FLOW_MIN_WIDTH, the bar form below it.
  // The flow also gives way to the bar form where its labels, measured, do
  // not fit; it is tried again only in a wider container, so the two forms
  // never alternate.
  let flowBox = $state(0);
  let flowMisfit = $state(0);
  let flowFit: boolean | null = $state(null);
  const flowWide = $derived(flowBox >= FLOW_MIN_WIDTH && flowBox > flowMisfit);
  function onFlowFit(fits: boolean | null) {
    flowFit = fits;
    if (fits === false) flowMisfit = flowBox;
  }
  const missPages = $derived(outcomes ? outcomes.missAgent + outcomes.missOther : 0);
  const stop = $derived(view ? htmlCacheStop(view, poll.data?.breaker ?? null, poll.data?.gaps?.blocking.length ?? 0) : null);
  const lead = $derived(view ? htmlCacheLead(view, stop) : null);
  const counters = $derived(poll.data?.counters ?? []);
  // The served count by class: the lead gives the total, so the line shows only with its classes.
  const servedSplit = $derived(view !== undefined && view.servedHtml > 0 && servedSplitAgrees(view));
  const gaps: HtmlCacheGaps | null = $derived(poll.data?.gaps ?? null);
  const breaker = $derived(poll.data?.breaker ?? null);
  let rearmNote: string | null = $state(null);
  // The module's own refusal (a 403 with its reason text): the server takes
  // re-arms from itself only while its admin pages are public. Said in place
  // of the generic error; any other 403 (a proxy, an access rule, a
  // cross-origin refusal) gives the generic error with its reason. Nothing
  // is retried.
  let rearmRefused = $state(false);
  let rearming = $state(false);
  async function rearm(b: HtmlCacheBreakerView) {
    if (rearming) return;
    rearming = true;
    rearmRefused = false;
    rearmNote = await api.rearmHtmlCacheBreaker(b.rearmGeneration, b.rearmTripTimeS).then(rearmMessage, (e: unknown) => {
      if (isRearmRefusal(e)) {
        rearmRefused = true;
        return null;
      }
      return `${breakerText.rearmFailed}: ${e instanceof Error ? e.message : String(e)}`;
    });
    rearming = false;
    void poll.refresh();
  }
</script>

{#snippet breakerSection()}
  {#if breaker}
    <div role="alert" data-testid="html-cache-breaker">
      <p class="note"><strong>{breakerText.heading}: {breakerText.tripped}</strong>{#if breaker.counter}: <code>{breaker.counter}</code>{/if}{#if breaker.since}{" "}{breakerText.since} {breaker.since}{/if}.
        {breakerText.runsAt} {breaker.mode} ({breakerText.generation} {breaker.generation}).</p>
      {#if breaker.unreadable}
        <p class="note">{breakerText.unreadable}</p>
      {:else}
        <p class="note">{breakerText.classes[breaker.state]}{#if breaker.counterText}{" "}({breaker.counterText}){/if}</p>
      {/if}
      {#if breaker.writePending}<p class="note">{breakerText.pending}</p>{/if}
      {#if !breaker.persisted}<p class="note">{breakerText.notPersisted}</p>{/if}
      {#if breaker.rearmable && scope.publicByConfig}
        <!-- Public by configuration: anyone who opens the console could press it. The state stays. -->
        <p class="note" data-testid="html-cache-breaker-rearm-public">
          {breakerText.rearmPublic}
          <a href={DOCS.htmlCacheBreaker} target="_blank" rel="noopener noreferrer">{breakerText.rearmRefusedDocLink}</a>
          {breakerText.rearmRefusedDocRest}
        </p>
      {:else if breaker.rearmable}
        {#if breaker.state === "content"}<p class="note">{breakerText.rearmContent}</p>{/if}
        <button type="button" class="btn btn-secondary" data-testid="html-cache-breaker-rearm" disabled={rearming} onclick={() => rearm(breaker)}>
          {rearming ? breakerText.rearming : breakerText.rearm}
        </button>
      {/if}
    </div>
  {/if}
  {#if rearmNote}<p class="note" role="status" data-testid="html-cache-breaker-rearm-result">{rearmNote}</p>{/if}
  {#if rearmRefused}
    <p class="note" role="status" data-testid="breaker-rearm-refused">
      {breakerText.rearmRefused}
      <a href={DOCS.htmlCacheBreaker} target="_blank" rel="noopener noreferrer">{breakerText.rearmRefusedDocLink}</a>
      {breakerText.rearmRefusedDocRest}
    </p>
  {/if}
{/snippet}

{#snippet gapsSection()}
  {#if gaps && gaps.blocking.length > 0}
    <div data-testid="html-cache-gaps">
      <p class="note"><strong>{text.gapsHeading}:</strong></p>
      <ul>
        {#each gaps.blocking as gap (gap.code)}
          <li data-testid="html-cache-gap-{gap.code}">{gap.what}. {text.gapFix}: {gap.fix}</li>
        {/each}
      </ul>
    </div>
  {/if}
  {#if gaps && gaps.notes.length > 0}
    <div data-testid="html-cache-gap-notes">
      <p class="note"><strong>{text.gapNotes}:</strong></p>
      <ul>
        {#each gaps.notes as gap (gap.code)}
          <li data-testid="html-cache-gap-{gap.code}">{gap.what}. {gap.fix}</li>
        {/each}
      </ul>
    </div>
  {/if}
{/snippet}

{#snippet rangeToggle()}
  <div class="range-row">
    <div class="control-group" role="group" aria-label={latencyText.views}>
      <button type="button" class="btn btn-secondary btn-compact" aria-pressed={range === "all"} onclick={() => (range = "all")}>{latencyText.viewAll}</button>
      <button type="button" class="btn btn-secondary btn-compact" aria-pressed={range === "window"} onclick={() => (range = "window")}>{latencyText.viewWindow}</button>
    </div>
    <p class="note" data-testid={range === "all" ? "html-cache-latency-since" : "html-cache-latency-window"}>
      {#if range === "all" && sinceText !== null && poll.data?.latencySince}{latencyText.since} <time datetime={formatIsoTitle(poll.data.latencySince)} title={formatIsoTitle(poll.data.latencySince)}>{sinceText}</time>.{:else}{windowText}{/if}
    </p>
  </div>
  {#if hist}
    <!-- The histograms are read once a minute: their cards carry their own read time. -->
    <p class="note" data-testid="html-cache-hist-read">
      {latencyText.readAt} <time datetime={formatIsoTitle(hist.at)} title={formatIsoTitle(hist.at)}>{formatClock(hist.at)}</time>{latencyText.readEvery}
    </p>
  {/if}
{/snippet}

{#snippet glance()}
  <section class="daemon-section" aria-labelledby="html-cache-glance-heading" data-testid="html-cache-glance">
    <h2 class="section-title" id="html-cache-glance-heading">{o.glance}</h2>
    {#if hist}{@render rangeToggle()}{/if}
    <div class="stat-tiles glance-tiles">
      {#if outcomes}
        {@const hit = hitRate(outcomes)}
        <StatTile
          testid="html-cache-hit-rate"
          label={o.hitRate}
          value={shareText(hit)}
          ratio={{ ...hit, base: "timed pages looked up", window: rangeWindow, source: "module" }}
        >
          <p class="note">{baseText(hit, "timed pages looked up")}</p>
        </StatTile>
        {#if fastShare}
          <StatTile
            testid="html-cache-under-100"
            label={o.under100}
            value={fastShare.whole >= UNDER_MIN_PAGES ? shareText(fastShare) : o.tooFew}
            ratio={fastShare.whole >= UNDER_MIN_PAGES ? { ...fastShare, base: "timed pages served from the cache", window: rangeWindow, source: "module" } : null}
          >
            <p class="note" data-testid="html-cache-under-100-base">{fastShare.whole >= UNDER_MIN_PAGES ? `of ${formatCount(fastShare.whole)} timed pages served from the cache` : o.tooFewBase(formatCount(UNDER_MIN_PAGES), formatCount(fastShare.whole))}</p>
          </StatTile>
        {/if}
      {/if}
      <StatTile
        testid="html-cache-stored"
        label={o.stored}
        value="{formatCount(view?.stored ?? 0)} times"
        ratio={{ ...share(view?.stored ?? 0, store.base), base: "pages checked for storing", window: "since the web server started or reloaded", source: "module" }}
      >
        <p class="note">{shareText(share(view?.stored ?? 0, store.base))} of {formatCount(store.base)} pages checked for storing</p>
        {#if windowed}<p class="note since-mark" data-testid="html-cache-stored-since">{o.sinceStart}</p>{/if}
      </StatTile>
      <StatTile testid="html-cache-top-fix" label={o.topFix} value={fix ? fix.row.label : o.none}>
        {#if fix}
          <p class="note">{formatCount(fix.row.count)} {fix.list.countLabel.toLowerCase()}, in "{fix.list.title}"</p>
        {:else}
          <p class="note">{o.noneLine}</p>
        {/if}
        {#if windowed}<p class="note since-mark" data-testid="html-cache-top-fix-since">{o.sinceStart}</p>{/if}
      </StatTile>
    </div>
  </section>
{/snippet}

{#snippet happened()}
  {#if outcomes}
    {@const parts = outcomeParts(outcomes)}
    {@const total = outcomeTotal(outcomes)}
    {@const rows = classRows(outcomes)}
    {@const totals = rows.map((r) => (r.ineligible === null || r.uncached === null ? null : r.served + r.miss + r.ineligible + r.uncached))}
    <section class="daemon-section" aria-labelledby="html-cache-happened-heading" data-testid="html-cache-outcomes" data-window={rangeWindow} data-source="module">
      <h2 class="section-title" id="html-cache-happened-heading">{flowText.heading}</h2>
      {#if total === 0}
        <p class="note">{latencyText.noSamples}.</p>
      {:else}
        {@const source = pageSourceParts(outcomes)}
        {@const partShares = formatShares(parts.map((p) => p.count))}
        {@const sourceShares = formatShares(source.map((p) => p.count))}
        {@const flowLines = flowTextLines(outcomes, samples ?? new Map(), rangeWindow)}
        {@const [, decided, comesFrom, sent] = flowText.heads}
        <!-- The flow where its container is wide enough for every label; the same figures as bars below that. -->
        <div class="flow-box" bind:clientWidth={flowBox} data-testid="flow-pages" data-min-width={FLOW_MIN_WIDTH} data-form={flowWide ? (flowFit ? "flow" : "") : flowBox > 0 ? "bars" : ""}>
          {#if flowWide}
            <FlowDiagram
              spec={htmlFlowSpec(outcomes)}
              width={Math.min(flowBox, FLOW_MAX_WIDTH)}
              label="{flowText.heading}: {formatCount(total)} {TERMS.htmlPagesAnswered}. {parts.map((p) => `${p.label}: ${formatCount(p.count)}`).join('; ')}. {flowText.storedCopy}: {formatCount(source[0].count)}; {flowText.origin}: {formatCount(source[1].count)}. {flowText.stage}: {flowText.pages(total)}."
              describedby="html-cache-flow-text"
              testid="html-cache-flow"
              onfit={onFlowFit}
            />
            <!-- The image's description, present while "Read as text" below is closed. -->
            <p id="html-cache-flow-text" hidden>{flowLines.join(" ")}</p>
          {:else if flowBox > 0}
            <p class="bar-label">{decided} ({formatCount(total)} {TERMS.htmlPagesAnswered})</p>
            <SegmentedBar {parts} label="{decided}: {formatCount(total)} {TERMS.htmlPagesAnswered}" describedby="html-cache-outcome-table" testid="html-cache-outcome-bar" />
            <div class="fit-frame" use:scrollRegion={decided}>
            <table class="data-inline outcome-table wrap-table" id="html-cache-outcome-table" data-testid="html-cache-outcome-table">
              <caption class="visually-hidden">{decided}</caption>
              <thead><tr><th scope="col">{o.part}</th><th scope="col" class="num">{o.count}</th><th scope="col" class="num">{o.share}</th></tr></thead>
              <tbody>
                {#each parts as p, i (p.key)}
                  <tr data-part={p.key}>
                    <th scope="row"><span class="split-swatch {p.cls}" aria-hidden="true"></span>{p.label} <span class="row-note">{p.legend}</span></th>
                    <td class="num">{formatCount(p.count)}</td>
                    <td class="num">{partShares[i]}</td>
                  </tr>
                {/each}
              </tbody>
            </table>
            </div>
            <p class="bar-label">{comesFrom}</p>
            <SegmentedBar parts={source} label="{comesFrom}: {formatCount(total)} {TERMS.htmlPagesAnswered}" describedby="html-cache-source-table" testid="html-cache-source-bar" />
            <div class="fit-frame" use:scrollRegion={comesFrom}>
            <table class="data-inline outcome-table wrap-table" id="html-cache-source-table" data-testid="html-cache-source-table">
              <caption class="visually-hidden">{comesFrom}</caption>
              <thead><tr><th scope="col">{o.part}</th><th scope="col" class="num">{o.count}</th><th scope="col" class="num">{o.share}</th></tr></thead>
              <tbody>
                {#each source as p, i (p.key)}
                  <tr data-part={p.key}>
                    <th scope="row"><span class="split-swatch {p.cls}" aria-hidden="true"></span>{p.label}{#if p.note}{" "}<span class="row-note">{p.note}</span>{/if}</th>
                    <td class="num">{formatCount(p.count)}</td>
                    <td class="num">{sourceShares[i]}</td>
                  </tr>
                {/each}
              </tbody>
            </table>
            </div>
            <p class="bar-label">{sent}</p>
            <div class="flow-stage" data-testid="html-cache-stage">{flowText.stage}<span class="row-note">{flowText.pages(total)}</span></div>
          {/if}
        </div>
        {@const timing = timingRows(samples ?? new Map())}
        <h3 class="minor-title" id="html-cache-timing-heading">{flowText.timingHeading}</h3>
        <div class="fit-frame" use:scrollRegion={flowText.timingHeading}>
        <table class="data-inline wrap-table stack-table" aria-labelledby="html-cache-timing-heading" data-testid="flow-timing">
          <thead><tr><th scope="col">{comesFrom}</th><th scope="col" class="num">{latencyText.under10}</th><th scope="col" class="num">{latencyText.under100}</th><th scope="col" class="num">{o.count}</th></tr></thead>
          {#each [timing.filter((r) => !r.fromOrigin), timing.filter((r) => r.fromOrigin)] as group, gi (gi)}
            <tbody>
              {#if gi === 1}<tr class="group-row"><th scope="rowgroup" colspan="4">{flowText.fromOrigin}</th></tr>{/if}
              {#each group as r (r.key)}
                <tr data-testid="flow-timing-{r.key}" class:indent={r.fromOrigin}>
                  <th scope="row">{r.label}</th>
                  <td class="num" data-label={latencyText.under10} title={r.pages < BAND_COUNT_MIN ? latencyText.tooFewBands : null}>{timingCell(r.under10)}</td>
                  <td class="num" data-label={latencyText.under100} title={r.pages < BAND_COUNT_MIN ? latencyText.tooFewBands : null}>{timingCell(r.under100)}</td>
                  <td class="num" data-label={o.count}>{formatCount(r.pages)}</td>
                </tr>
              {/each}
            </tbody>
          {/each}
        </table>
        </div>
        <p class="note" data-testid="flow-timing-note">{latencyText.span}</p>
        <p class="note" data-testid="flow-rewrite-note">{flowText.rewriteNote}</p>
        <p class="note" data-testid="flow-stored-note">{flowText.storedLine(view?.stored ?? 0)}{#if windowed}{" "}{o.sinceStart}{/if}</p>
        {#if outcomes.markdown > 0}<p class="note" data-testid="html-cache-markdown-note">{o.markdownNote(outcomes.markdown)}</p>{/if}
        <p class="note" data-testid="flow-population">{DEFINITIONS.htmlPagesAnswered}</p>
        {#if flowWide}
          <details class="flow-text" data-testid="flow-text">
            <summary>{flowText.readAsText}</summary>
            <ol data-testid="flow-text-lines">
              {#each flowLines as line, i (i)}<li>{line}</li>{/each}
            </ol>
          </details>
        {/if}
      {/if}
    </section>
    <section class="daemon-section" aria-labelledby="html-cache-by-class-heading" data-testid="html-cache-by-class" data-window={rangeWindow} data-source="module">
      <h2 class="section-title" id="html-cache-by-class-heading">{o.byClass}</h2>
      {#if totals[0] !== null && totals[1] !== null && totals[0] + totals[1] > 0}
        <SegmentedBar
          parts={[
            { key: "agents", label: agentsLabel, count: totals[0], cls: "who-agents" },
            { key: "others", label: o.others, count: totals[1], cls: "who-others" },
          ]}
          label={o.traffic}
          describedby="html-cache-class-table"
          testid="html-cache-class-bar"
        />
      {/if}
      <div class="fit-frame" use:scrollRegion={o.byClass}>
      <table class="data-inline wrap-table stack-table" id="html-cache-class-table" data-testid="html-cache-class-table">
        <caption class="visually-hidden">{o.byClass}</caption>
        <thead>
          <tr>
            <th scope="col">{o.whoAsked}</th>
            <th scope="col" class="num">{o.hitRate}</th>
            <th scope="col" class="num">{o.lookedUp}</th>
            {#if outcomes.split}
              <th scope="col" class="num">{parts[2].label}</th>
              <th scope="col" class="num">{parts[3].label}</th>
            {/if}
          </tr>
        </thead>
        <tbody>
          {#each rows as r, i (r.key)}
            <tr data-testid={r.testid}>
              <th scope="row">{#if totals[i] !== null}<span class="split-swatch {i === 0 ? 'who-agents' : 'who-others'}" aria-hidden="true"></span>{/if}{r.key === "agents" ? agentsLabel : o.others}</th>
              <td class="num" data-label={o.hitRate} data-ratio={r.hit.percent ?? ""} data-base="{formatCount(r.hit.whole)} timed pages looked up">{shareText(r.hit)}</td>
              <td class="num" data-label={o.lookedUp}>{formatCount(r.hit.whole)}</td>
              {#if outcomes.split}
                <td class="num" data-label={parts[2].label}>{formatCount(r.ineligible)}</td>
                <td class="num" data-label={parts[3].label}>{formatCount(r.uncached)}</td>
              {/if}
            </tr>
          {/each}
        </tbody>
      </table>
      </div>
      {#if outcomes.split}
        <!-- What happened to each class's pages, under a heading of its own: the outcome colours,
             apart from the who-asked colours above. The key repeats what each bar's name says, so
             assistive technology reads the bars, not the key. -->
        <h3 class="minor-title" id="html-cache-class-outcomes-heading">{o.happenedByClass}</h3>
        <p class="class-legend" data-testid="html-cache-class-legend" aria-hidden="true">
          {#each parts as p (p.key)}<span class="legend-item"><span class="split-swatch {p.cls}" aria-hidden="true"></span>{p.label}</span>{/each}
        </p>
        {#each rows as r (r.key)}
          {@const classParts = [
            { key: "served", label: parts[0].label, count: r.served, cls: "part-1" },
            { key: "miss", label: parts[1].label, count: r.miss, cls: "part-2" },
            { key: "ineligible", label: parts[2].label, count: r.ineligible ?? 0, cls: "part-3" },
            { key: "uncached", label: parts[3].label, count: r.uncached ?? 0, cls: "part-4" },
          ]}
          <p class="bar-label">{r.key === "agents" ? agentsLabel : o.others}</p>
          <SegmentedBar parts={classParts} label="{r.key === 'agents' ? agentsLabel : o.others}: {o.happened}" describedby="html-cache-class-table" testid="html-cache-class-outcome-{r.key}" />
        {/each}
      {/if}
      {#if !signedSeen}
        <p class="note" data-testid="html-cache-signed-none">{o.signedNone}{#if sigNote}{" "}{sigNote}{/if}{#if signersSeen(poll.data?.signers ?? null)}{" "}{SIGNED_CARD_COUNTS_APART}{/if}</p>
      {/if}
    </section>
  {/if}
{/snippet}

{#snippet storeBar()}
  <SegmentedBar
    parts={store.parts}
    label="{formatCount(store.base)} pages checked for storing"
    describedby="html-cache-store-table"
    testid="html-cache-store-bar"
    outlined={reportOnly}
  />
  <div class="fit-frame" use:scrollRegion={`${formatCount(store.base)} pages checked for storing`}>
  <table class="data-inline outcome-table wrap-table" id="html-cache-store-table" data-testid="html-cache-store-table">
    <caption class="visually-hidden">{formatCount(store.base)} pages checked for storing</caption>
    <thead><tr><th scope="col">{o.part}</th><th scope="col" class="num">{o.count}</th><th scope="col" class="num">{o.share}</th></tr></thead>
    <tbody>
      {#each store.parts as p (p.key)}
        <tr data-part={p.key}>
          <th scope="row"><span class="split-swatch {p.cls}" aria-hidden="true"></span>{p.label}{#if p.note}{" "}<span class="row-note">{p.note}</span>{/if}</th>
          <td class="num">{formatCount(p.count)}</td>
          <td class="num">{shareText(share(p.count, store.base))}</td>
        </tr>
      {/each}
    </tbody>
  </table>
  </div>
{/snippet}

{#snippet wouldHappen()}
  <section class="daemon-section outlined-section" aria-labelledby="html-cache-would-heading" data-testid="html-cache-would-happen">
    <h2 class="section-title" id="html-cache-would-heading">{o.wouldHappen}</h2>
    {@render storeBar()}
  </section>
{/snippet}

{#snippet reasons()}
  <section class="daemon-section" aria-labelledby="html-cache-reasons-heading" data-testid="html-cache-reasons">
    <h2 class="section-title" id="html-cache-reasons-heading">{fix ? o.whatToChange : o.whyNot}</h2>
    {#if windowed}<p class="note since-mark" data-testid="html-cache-reasons-since">{o.sinceStart}</p>{/if}
    {#each lists as list (list.id)}
      {#if list.groups.length > 0 || (list.id === "not-stored" && store.base > 0 && !reportOnly) || (list.id === "not-eligible" && notGet > 0)}
        <h3 class="minor-title" id="html-cache-list-{list.id}">{list.title}</h3>
        {#if list.id === "not-eligible"}
          {#if list.groups.length > 0}
            {#if !reportOnly}<p class="note">{o.notEligibleNote}</p>{/if}
            <RankedBars {list} testid="html-cache-list-not-eligible" />
          {/if}
          {#if notGet > 0}<p class="note" data-testid="html-cache-not-get">{o.notGet(formatCount(notGet), servesFromStore(view?.mode ?? null) && !!outcomes)}</p>{/if}
        {:else if list.id === "not-stored"}
          {#if !reportOnly}{@render storeBar()}{/if}
          {#if list.groups.length > 0}
            <p class="note" data-testid="html-cache-refused-by-response">{store.parts[2].label}: {formatCount(store.parts[2].count)}</p>
            <RankedBars {list} barClass="part-2" fixableClass="part-2" testid="html-cache-list-not-stored" />
          {/if}
          {#if (view?.freshBodyChanged ?? 0) > 0}<p class="note" data-testid="html-cache-fresh-changed">{o.freshChanged(formatCount(view?.freshBodyChanged ?? 0), view?.htmlFallthroughs.find((r) => r.name === "capped")?.count === view?.freshBodyChanged)}</p>{/if}
        {:else}
          <RankedBars {list} testid="html-cache-list-lookup" />
          <!-- Both figures since the web server started, and only when the list's is the larger. -->
          {#if hist && range === "all" && missPages > 0 && (list.base ?? 0) > missPages}<p class="note" data-testid="html-cache-lookup-note">{o.lookupNote(formatCount(missPages))}</p>{/if}
        {/if}
      {/if}
    {/each}
    <p class="note" data-testid="html-cache-log">{text.decisionLog}</p>
  </section>
{/snippet}

<div class="page">
  <PageHeader
    title={text.heading}
    subtitle={text.subtitle}
    {updatedAt}
    refresh={{
      autoRefresh: poll.autoRefresh,
      intervalMs: 15_000,
      onToggle: toggleAutoRefresh,
      onRefresh: () => poll.refresh(),
    }}
  >
    {#snippet toolbar()}
      {#if parent}<a href={parent.path} data-testid="html-cache-back">Back to {parent.label}</a>{/if}
    {/snippet}
  </PageHeader>
  <RefreshNotice error={poll.error} {updatedAt} nextAt={poll.nextAt} />
{#if poll.loading && !view}
  <p class="loading">Loading the HTML cache's counters…</p>
{:else if !view && poll.error}
  <LoadError error={poll.error} noun="the HTML cache's counters" onretry={() => poll.refresh()} />
{/if}
{#if view}
  <div id="html-cache-report">
    <!-- Lead by mode: what the HTML cache does on this server, in one line. -->
    {#if view.state === "off"}
      <p class="lead-line" data-testid="html-cache-lead">{page.leadOff} <a href={DOCS.htmlCache} target="_blank" rel="noopener noreferrer">{page.howToTurnOn}</a></p>
    {:else if lead !== null}
      <p class="lead-line" data-testid="html-cache-lead">{lead}</p>
    {:else if view.state === "waiting"}
      <p class="note" data-testid="html-cache-waiting">{view.mode === "report-only" ? text.waitingReportOnly : text.waiting}</p>
    {:else if view.state === "unavailable"}
      {#if !(gaps && gaps.blocking.length > 0)}<p class="note" data-testid="html-cache-unavailable">{text.unavailable}</p>{/if}
    {:else}
      <p class="note" data-testid="html-cache-mode">
        {text.mode}: {view.mode === null ? text.modeUnknown : text.modeNames[view.mode]}{view.modeInferred ? ` ${text.inferred}` : ""}.
        {view.mode === "serve-variants" ? text.introServe : text.intro}
      </p>
    {/if}
    {#if view.state !== "off"}
      <!-- What serving needs, only while it is not shown to be met. -->
      {#if requirementShown(view, stop)}<p class="note" data-testid="html-cache-requirements">{page.requirements}</p>{/if}
      <!-- A tripped breaker stays at the top: nothing below is served while it holds. -->
      {@render breakerSection()}
      {@render gapsSection()}
    {/if}
    {#if view.state === "reporting" && servesFromStore(view.mode)}
      {@render glance()}
      {#if outcomes}{@render happened()}{/if}
    {:else if view.state === "reporting" && reportOnly && store.base > 0}
      {@render wouldHappen()}
    {/if}
    {#if view.state === "reporting"}
      {#if servesFromStore(view.mode) && !gaps?.known}<p class="note" data-testid="html-cache-agent-optimize">{text.agentOptimizeOff}</p>{/if}
      {#if view.variantsOnlyNow || view.variantsOnlyTotal > 0}
        <div data-testid={view.variantsOnlyNow ? "html-cache-variants-only" : "html-cache-variants-only-history"}>
          {#if view.variantsOnlyNow}
            <p class="note"><strong>{text.variantsOnly}.</strong> {text.variantsOnlyIntro}</p>
          {:else}
            <p class="note">{formatCount(view.variantsOnlyTotal)} {text.variantsOnlyHistory}</p>
          {/if}
        </div>
      {/if}
      {#if view.servingBlocked || view.servingUnavailableTotal > 0}
        <div data-testid={view.servingBlocked ? "html-cache-degraded" : "html-cache-degraded-history"}>
          {#if view.servingBlocked}
            <p class="note"><strong>{text.degraded}.</strong> {text.mode}: {view.mode === null ? text.modeUnknown : text.modeNames[view.mode]}. {text.degradedIntro}</p>
            <ul class="report-list">
              {#each text.degradedCauses as cause (cause)}<li>{cause}</li>{/each}
            </ul>
          {:else}
            <!-- Past, not now: the count, with the causes one click away. -->
            <p class="note">{text.unavailableSince(view.servingUnavailableTotal)}. {text.degradedHistory}</p>
            <details class="raw" data-testid="html-cache-degraded-causes">
              <summary>{text.degradedCausesSummary}</summary>
              <ul class="report-list">
                {#each text.degradedCauses as cause (cause)}<li>{cause}</li>{/each}
              </ul>
            </details>
          {/if}
        </div>
      {/if}
      {#if view.warnings.length > 0}
        <div role="alert" data-testid="html-cache-warnings">
          <h2 class="section-title">{text.warnings}</h2>
          <ul class="report-list">
            {#each view.warnings as w (w.name)}<li><code>{w.name}</code>: {formatCount(w.count)}. {w.text}</li>{/each}
          </ul>
        </div>
      {/if}
      {#if servedSplit}
        <p class="note" data-testid="html-cache-served">
          {text.servedByClassLine}: {text.classC1} {formatCount(view.servedHtmlC1)}; {text.classC3} {formatCount(view.servedHtmlC3)}; {text.classPreference} {formatCount(view.servedHtmlMarkdownPreference)}; {text.classUnclassed} {formatCount(view.servedHtmlUnclassed)}.
        </p>
      {/if}
      {#if view.markdownServedBr + view.markdownServedGzip + view.markdownServedIdentity > 0}
        <p class="note" data-testid="html-cache-markdown-codings">
          {text.markdownCodings}: {text.markdownBr} {formatCount(view.markdownServedBr)}; {text.markdownGzip} {formatCount(view.markdownServedGzip)}; {text.markdownIdentity} {formatCount(view.markdownServedIdentity)}.
        </p>
      {/if}
      {#if markdownRate !== null}
        <p class="note" data-testid="html-cache-markdown-rate">{text.markdownRateLine}: {markdownRate}</p>
      {/if}
      {#if grace !== null}
        <p class="note" data-testid="html-cache-grace">{text.graceLine}: {grace}</p>
      {/if}
    {/if}
    {#if hist && servesFromStore(view.mode)}
      <HtmlCacheLatencyCard {samples} {agentsLabel} {range} timeRange={rangeWindow} stale={hist.stale} />
    {/if}
    {#if view.state === "reporting" && lists.some((l) => l.groups.length > 0)}
      {@render reasons()}
    {/if}
    {#if view.state === "reporting" && view.settings}
      <section class="daemon-section" aria-labelledby="html-cache-settings-heading">
        <h2 class="section-title" id="html-cache-settings-heading" data-testid="html-cache-settings-title">{page.settingsHeading}</h2>
        <table class="data-inline settings-table" data-testid="html-cache-settings" aria-labelledby="html-cache-settings-heading">
          <tbody>
            {#each settingRows(view.settings, view.mode) as row (row.label)}
              <tr><th scope="row">{row.label}</th><td>{#if row.code}<code>{row.value}</code>{:else}{row.value}{/if}</td></tr>
            {/each}
          </tbody>
        </table>
        <!-- Only where an older library was seen: a met requirement is not repeated as if it were not. -->
        {#if view.variantsOnlyNow || view.variantsOnlyTotal > 0}<p class="note" data-testid="html-cache-settings-library">{text.settingsLibrary}</p>{/if}
        {#if servesFromStore(view.mode)}
          <p class="note" data-testid="html-cache-removed-after-write">{page.removedAfterWrite(formatCount(view.invalidatedUnsafe))}</p>
        {/if}
      </section>
    {/if}
    {#if poll.data?.signers}
      <SignedAgentsCard view={poll.data.signers} wholeServerConsole={scope.isGlobal} />
    {/if}
    {#if counters.length > 0}
      <details class="raw" data-testid="html-cache-all-counters">
        <summary>{page.allCounters}</summary>
        <!-- svelte-ignore a11y_no_noninteractive_tabindex -->
        <div class="table-frame" role="region" aria-label={page.allCounters} tabindex="0">
        <table class="data">
          <thead><tr><th scope="col">{page.counter}</th><th scope="col" class="num">{page.value}</th><th scope="col">{page.meaning}</th></tr></thead>
          <tbody>
            {#each counters as row (row.name)}
              <tr><td><code>{row.name}</code></td><td class={row.kind === "count" ? "num" : "num time"}>{counterValueText(row)}</td><td>{row.meaning}</td></tr>
            {/each}
          </tbody>
        </table>
        </div>
      </details>
    {/if}
  </div>
{/if}
</div>

<style>
  .lead-line {
    margin: 0 0 var(--ps-space-xs);
    font-size: var(--ps-font-size-lg, 1.125rem);
  }
  /* The report's lists and tables sit inside the section like the page's
     other cards: indented bullets, small tables with a caption apart from
     their column headers. */
  .report-list {
    margin: var(--ps-space-xs) 0 var(--ps-space-sm);
    padding-left: 1.25rem;
    font-size: var(--ps-font-size-sm);
  }
  .report-list li + li {
    margin-top: var(--ps-space-xs);
  }
  .range-row {
    display: flex;
    flex-wrap: wrap;
    align-items: center;
    gap: var(--ps-space-xs) var(--ps-space-md);
    margin-bottom: var(--ps-space-sm);
  }
  .range-row > p {
    margin: 0;
  }
  .glance-tiles {
    margin-bottom: var(--ps-space-md);
  }
  .outcome-table th[scope="row"] {
    font-weight: normal;
    text-align: left;
  }
  .row-note {
    display: block;
    font-size: var(--ps-font-size-xs);
    color: var(--ps-text-secondary);
  }
  /* The settings' values are sentences and lists: they wrap on a narrow
     screen instead of widening the page. */
  .settings-table td,
  .settings-table th {
    white-space: normal;
    overflow-wrap: anywhere;
  }
  /* A part's or a class's name and its meaning wrap between words; a figure
     and its column head never break: a table wider than a phone scrolls in
     its own frame. */
  .wrap-table th:not(.num),
  .wrap-table td:not(.num) {
    white-space: normal;
    overflow-wrap: break-word;
  }
  .wrap-table .num {
    white-space: nowrap;
  }
  /* A row's name keeps room for two or three words a line; the figures
     scroll beside it on the narrowest screens. */
  .wrap-table tbody th[scope="row"] {
    min-width: 8rem;
  }
  /* Scrolls sideways inside itself, never the page; no frame of its own. */
  .fit-frame {
    width: 0;
    min-width: 100%;
    overflow-x: auto;
  }
  /* A phone stacks each row of the by-class table: the class on a line of
     its own, then its figures as name and value pairs, all on screen. */
  @media (max-width: 639px) {
    .stack-table,
    .stack-table tbody {
      display: block;
    }
    .stack-table thead {
      position: absolute;
      width: 1px;
      height: 1px;
      overflow: hidden;
      clip-path: inset(50%);
      white-space: nowrap;
    }
    .stack-table tbody tr {
      display: flex;
      flex-wrap: wrap;
      gap: 0 var(--ps-space-md);
      padding: var(--ps-space-xs) 0;
    }
    .stack-table.wrap-table tbody th[scope="row"] {
      display: block;
      flex: 1 0 100%;
      min-width: 0;
    }
    .stack-table td.num {
      display: flex;
      flex-direction: column;
      text-align: left;
      padding-left: 0;
    }
    .stack-table td[data-label]::before {
      content: attr(data-label);
      content: attr(data-label) / "";
      font-size: var(--ps-font-size-xs);
      color: var(--ps-text-secondary);
    }
  }
  .time {
    white-space: nowrap;
  }
  .split-swatch {
    display: inline-block;
    width: 0.75em;
    height: 0.75em;
    margin-right: var(--ps-space-xs);
    border-radius: 2px;
    vertical-align: baseline;
  }
  .bar-label {
    margin: var(--ps-space-sm) 0 0;
    font-size: var(--ps-font-size-sm);
  }
  /* The flow's container: its width decides between the flow and the bars. */
  .flow-box {
    min-width: 0;
    margin-bottom: var(--ps-space-md);
  }
  /* The one stage every page goes through, as one block the width of the bars above it. */
  .flow-stage {
    padding: var(--ps-space-xs) var(--ps-space-sm);
    margin: var(--ps-space-xs) 0 0;
    border: 1px solid var(--ps-border);
    border-radius: var(--ps-border-radius);
    font-weight: 600;
  }
  .flow-stage .row-note {
    font-weight: normal;
  }
  .group-row th {
    font-weight: normal;
    text-align: left;
    color: var(--ps-text-secondary);
  }
  .indent th[scope="row"] {
    padding-left: var(--ps-space-lg);
    font-weight: normal;
  }
  .flow-text {
    margin-top: var(--ps-space-sm);
  }
  .outlined-section {
    padding: var(--ps-space-sm);
    border: 1px dashed var(--ps-border);
    border-radius: var(--ps-border-radius);
  }

  /* The key to the per-class bars: swatch and name, side by side, wrapping. */
  .class-legend {
    display: flex;
    flex-wrap: wrap;
    gap: 0 var(--ps-space-md);
    margin: var(--ps-space-sm) 0 var(--ps-space-xs);
    font-size: var(--ps-font-size-xs);
    color: var(--ps-text-secondary);
  }
</style>

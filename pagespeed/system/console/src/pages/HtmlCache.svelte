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
    reasonWord,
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
    isRearmRefusal,
    rearmMessage,
    type HtmlCacheBreakerView,
    type HtmlCacheGaps,
    servesFromStore,
    type HtmlCacheMode,
    type HtmlCacheSettings,
  } from "$lib/utils/html-cache";
  import { latencySinceMs } from "$lib/utils/html-cache-latency";
  import HtmlCacheLatencyCard from "$lib/HtmlCacheLatencyCard.svelte";

  const { api, scope } = useConsole();
  let mode: HtmlCacheMode = null;
  let settings: HtmlCacheSettings | null = null;
  let configFailures = 0;
  let configRetryAt = 0;
  // daemon_html_serve_unavailable at the previous poll: it only grows, so a
  // rise between two polls is what says serving is blocked now.
  let previousServeUnavailable: number | null = null;
  // The same for daemon_html_serve_cached_html_unavailable (library below 1.15).
  let previousVariantsOnly: number | null = null;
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
    return {
      result,
      breaker,
      gaps: htmlCacheGaps(variables, stats.timestamp_ms ?? Date.now()),
      latencySince: latencySinceMs(variables),
      counters: allHtmlCacheCounters(variables),
    };
  }
  const view = $derived(poll.data?.result);
  const lead = $derived(view ? htmlCacheLead(view) : null);
  const counters = $derived(poll.data?.counters ?? []);
  // The served count and its classes: on a serving page, or once anything was served.
  const servedSplit = $derived(view !== undefined && (view.mode === "serve-cached-html" || view.servedHtml > 0));
  // The reason tables, each with its own unit: responses at the store, lookups, fall-throughs.
  const reasonTables = $derived.by(() => {
    if (!view) return [];
    const all = [
      { id: "store", testid: "html-cache-reasons", caption: text.reasons, countLabel: text.count, rows: view.reasons },
      { id: "lookup", testid: "html-cache-lookup-reasons", caption: text.lookupReasons, countLabel: text.lookupCount, rows: view.lookupReasons },
      { id: "engine", testid: "html-cache-store-refusals", caption: text.storeRefusals, countLabel: text.count, rows: servesFromStore(view.mode) ? view.storeRefusals : [] },
      { id: "html", testid: "html-cache-html-fallthroughs", caption: text.htmlFallthroughs, countLabel: text.count, rows: servesFromStore(view.mode) ? view.htmlFallthroughs : [] },
      { id: "markdown", testid: "html-cache-fallthroughs", caption: text.fallthroughs, countLabel: text.count, rows: servesFromStore(view.mode) ? view.fallthroughs : [] },
      { id: "would", testid: "html-cache-would-fallthroughs", caption: text.shadowReasons, countLabel: text.count, rows: view.wouldFallthroughs },
    ];
    return all.filter((t) => t.rows.length > 0);
  });
  const gaps: HtmlCacheGaps | null = $derived(poll.data?.gaps ?? null);
  const breaker = $derived(poll.data?.breaker ?? null);
  // undefined: a module without the latency histograms, so no card.
  const latencySince = $derived(poll.data?.latencySince);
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
      <p class="note"><strong>{breakerText.heading}: {breakerText.tripped}</strong>{#if breaker.counter}: <code>{breaker.counter}</code>{/if}{#if breaker.since} {breakerText.since} {breaker.since}{/if}.
        {breakerText.runsAt} {breaker.mode} ({breakerText.generation} {breaker.generation}).</p>
      {#if breaker.unreadable}
        <p class="note">{breakerText.unreadable}</p>
      {:else}
        <p class="note">{breakerText.classes[breaker.state]}{#if breaker.counterText} ({breaker.counterText}){/if}</p>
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
      <p class="note" data-testid="html-cache-requirements">{page.requirements}</p>
      <!-- A tripped breaker stays at the top: nothing below is served while it holds. -->
      {@render breakerSection()}
      {@render gapsSection()}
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
          {:else}
            <p class="note">{formatCount(view.servingUnavailableTotal)} {text.unavailableSince}. {text.degradedHistory}</p>
          {/if}
          <ul class="report-list">
            {#each text.degradedCauses as cause (cause)}<li>{cause}</li>{/each}
          </ul>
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
          {text.served}: {formatCount(view.servedHtml)}{#if servedSplitAgrees(view)}
            ({text.classC1} {formatCount(view.servedHtmlC1)}; {text.classC3} {formatCount(view.servedHtmlC3)}; {text.classPreference} {formatCount(view.servedHtmlMarkdownPreference)}; {text.classUnclassed} {formatCount(view.servedHtmlUnclassed)}){/if}.
        </p>
      {/if}
      {#if view.markdownServedBr + view.markdownServedGzip + view.markdownServedIdentity > 0}
        <p class="note" data-testid="html-cache-markdown-codings">
          {text.markdownCodings}: {text.markdownBr} {formatCount(view.markdownServedBr)}; {text.markdownGzip} {formatCount(view.markdownServedGzip)}; {text.markdownIdentity} {formatCount(view.markdownServedIdentity)}.
        </p>
      {/if}
    {/if}
    {#if latencySince !== undefined}
      <HtmlCacheLatencyCard sinceMs={latencySince} />
    {/if}
    {#if view.state === "reporting" && reasonTables.length > 0}
      <section class="daemon-section" aria-labelledby="html-cache-reasons-heading">
        <h2 class="section-title" id="html-cache-reasons-heading">{page.reasonsHeading}</h2>
        {#each reasonTables as t (t.id)}
          <table class="data-inline report-table" data-testid={t.testid}>
            <caption>{t.caption}</caption>
            <thead><tr><th scope="col">{text.reason}</th><th scope="col" class="num">{t.countLabel}</th></tr></thead>
            <tbody>
              {#each t.rows as row (row.name)}
                <tr><td title={row.name}>{reasonWord(row.name)}</td><td class="num">{formatCount(row.count)}</td></tr>
              {/each}
            </tbody>
          </table>
          {#if t.id === "lookup"}
            {#if view.refusedForLookupReasons > 0}
              <p class="note" data-testid="html-cache-refused-lookup-reasons">{text.refusedForLookupReasons}: {formatCount(view.refusedForLookupReasons)}</p>
            {/if}
            <p class="note" data-testid="html-cache-lookup-note">{text.lookupReasonsNote}</p>
          {/if}
        {/each}
        {#if servesFromStore(view.mode)}<p class="note" data-testid="html-cache-cookie-names">{text.blockingCookies}</p>{/if}
        <p class="note" data-testid="html-cache-log">{text.decisionLog}</p>
      </section>
    {/if}
    {#if view.state === "reporting" && view.settings}
      <section class="daemon-section" aria-labelledby="html-cache-settings-heading">
        <h2 class="section-title" id="html-cache-settings-heading" data-testid="html-cache-settings-title">{page.settingsHeading}</h2>
        <table class="data-inline" data-testid="html-cache-settings" aria-labelledby="html-cache-settings-heading">
          <tbody>
            {#each settingRows(view.settings, view.mode) as row (row.label)}
              <tr><th scope="row">{row.label}</th><td>{#if row.code}<code>{row.value}</code>{:else}{row.value}{/if}</td></tr>
            {/each}
          </tbody>
        </table>
        <p class="note">{text.settingsLibrary}</p>
        {#if servesFromStore(view.mode)}
          <p class="note" data-testid="html-cache-removed-after-write">{page.removedAfterWrite(formatCount(view.invalidatedUnsafe))}</p>
        {/if}
      </section>
    {/if}
    {#if counters.length > 0}
      <details class="raw" data-testid="html-cache-all-counters">
        <summary>{page.allCounters}</summary>
        <table class="data">
          <thead><tr><th scope="col">{page.counter}</th><th scope="col" class="num">{page.value}</th><th scope="col">{page.meaning}</th></tr></thead>
          <tbody>
            {#each counters as row (row.name)}
              <tr><td><code>{row.name}</code></td><td class="num">{formatCount(row.value)}</td><td>{row.meaning}</td></tr>
            {/each}
          </tbody>
        </table>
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
  .report-table {
    margin: var(--ps-space-sm) 0;
  }
</style>

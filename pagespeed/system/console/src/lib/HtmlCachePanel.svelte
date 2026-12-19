<!--
  SPDX-License-Identifier: Apache-2.0
  Copyright (c) 2024-2026 We-Amp B.V.
-->

<script lang="ts">
  // The HTML cache panel, from the module's own counters (html-cache.ts holds
  // the arithmetic and the wording). A read that fails shows nothing here: the
  // statistics page reports that on its own. The mode is read from the
  // configuration once; until that read succeeds it is inferred, and a failed
  // read is tried again only after a growing wait, not on every poll.
  import { tick } from "svelte";
  import { usePolling } from "$lib/api/polling.svelte";
  import { router } from "$lib/router.svelte";
  import { optimizerSection } from "$lib/utils/optimizer-status";
  import { markProgrammaticFocus } from "$lib/utils/programmatic-focus";
  import { useConsole } from "$lib/api/context";
  import { formatCount } from "$lib/utils/format";
  import { DOCS } from "$lib/data/product-facts-console";
  import {
    HTML_CACHE_TEXT as text,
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
  import { MARKDOWN_UNCONDITIONAL_TEXT as mdText, markdownUnconditionalView } from "$lib/utils/markdown-unconditional";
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
  // A link to this report (section=html-cache, the breaker finding's link):
  // the report renders after its own first answer, later than the page's
  // other sections, so it brings itself into view and takes the focus then.
  const focusSection = optimizerSection(router.params.get("section")) === "html-cache";
  let focusPending = focusSection;
  async function focusWhenRendered(): Promise<void> {
    for (let i = 0; i < 3 && poll.loading; i++) await tick();
    await tick();
    const heading = document.getElementById("optimizer-html-cache-heading");
    if (heading === null) return;
    focusPending = false;
    document.getElementById("optimizer-html-cache")?.scrollIntoView({ block: "start" });
    heading.setAttribute("tabindex", "-1");
    markProgrammaticFocus(heading);
    heading.focus({ preventScroll: true });
  }
  const poll = usePolling(async () => {
    const result = await sample();
    if (focusPending) void focusWhenRendered();
    return result;
  }, 15_000);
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
      unconditional: markdownUnconditionalView(variables),
      latencySince: latencySinceMs(variables),
    };
  }
  const view = $derived(poll.data?.result);
  const gaps: HtmlCacheGaps | null = $derived(poll.data?.gaps ?? null);
  const breaker = $derived(poll.data?.breaker ?? null);
  const unconditional = $derived(poll.data?.unconditional ?? null);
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

{#if view}
  <section class="daemon-section" id="optimizer-html-cache" aria-labelledby="optimizer-html-cache-heading">
    <h2 id="optimizer-html-cache-heading" class="section-title" data-page-focus={focusSection ? "" : undefined}>{text.heading}</h2>
    {#if view.state === "off"}
      <p class="note" data-testid="html-cache-off">{text.off}</p>
    {:else if view.state === "waiting"}
      <p class="note" data-testid="html-cache-waiting">{view.mode === "report-only" ? text.waitingReportOnly : text.waiting}</p>
      {@render gapsSection()}
      {@render breakerSection()}
    {:else if view.state === "unavailable"}
      {#if gaps && gaps.blocking.length > 0}
        {@render gapsSection()}
      {:else}
        <p class="note" data-testid="html-cache-unavailable">{text.unavailable}</p>
        {@render gapsSection()}
      {/if}
      {@render breakerSection()}
    {:else}
      <p class="note" data-testid="html-cache-mode">
        {text.mode}: {view.mode === null ? text.modeUnknown : text.modeNames[view.mode]}{view.modeInferred ? ` ${text.inferred}` : ""}.
        {view.mode === "serve-cached-html" ? text.introCached : view.mode === "serve-variants" ? text.introServe : text.intro}
      </p>
      {#if servesFromStore(view.mode) && !gaps?.known}<p class="note" data-testid="html-cache-agent-optimize">{text.agentOptimizeOff}</p>{/if}
      <p class="note" data-testid="html-cache-log">{text.decisionLog}</p>
      {@render gapsSection()}
      {@render breakerSection()}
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
          <h3 class="minor-title">{text.warnings}</h3>
          <ul class="report-list">
            {#each view.warnings as w (w.name)}<li><code>{w.name}</code>: {formatCount(w.count)}. {w.text}</li>{/each}
          </ul>
        </div>
      {/if}
      {#if view.settings}
        {@const st = view.settings}
        <h3 class="minor-title" data-testid="html-cache-settings-title">{text.settings}</h3>
        <ul class="report-list" data-testid="html-cache-settings" aria-label={text.settings}>
          {#if view.mode === "serve-cached-html"}
            <li>{text.settingScope}: <code>{st.scope}</code>{#if st.scope === "agents" || st.scope === "all"}{" "}({text.settingScopeNote[st.scope]}){/if}</li>
            <li>{text.settingCap}: {st.maxAgeS === null ? text.settingUnknown : st.maxAgeS === 0 ? text.settingCapNone : `${formatCount(st.maxAgeS)} s`}</li>
          {/if}
          {#if servesFromStore(view.mode)}
            <li>{text.settingAgentDefault}: {st.agentDefaultMaxAgeS === null ? text.settingUnknown : st.agentDefaultMaxAgeS === 0 ? text.settingAgentDefaultOff : `${formatCount(st.agentDefaultMaxAgeS)} s`}</li>
          {/if}
          <li>{text.settingCredentialed}: <code>{st.credentialed}</code>{#if st.credentialed === "anonymous-only" || st.credentialed === "explicit-public"}{" "}({text.settingCredentialedNote[st.credentialed]}){/if}</li>
          <li>{text.settingIgnoreList}: {st.ignoreList === null ? text.settingUnknown : st.ignoreList ? text.settingIgnoreOn : text.settingIgnoreOff}</li>
          <li>{text.settingAdditions}: {#if st.additions.length === 0}{text.settingNone}{:else}{#each st.additions as name, i (name)}{i > 0 ? ", " : ""}<code>{name}</code>{/each}{/if}</li>
        </ul>
        <p class="note">{text.settingsLibrary}</p>
      {/if}
      {#if view.mode === "serve-cached-html" || view.servedHtml + view.agentHtmlRequests + view.shadowSampled > 0}
        <ul class="report-list" data-testid="html-cache-served">
          <li>{text.served}: {formatCount(view.servedHtml)}
            ({text.classC1} {formatCount(view.servedHtmlC1)}; {text.classC3} {formatCount(view.servedHtmlC3)}; {text.classPreference} {formatCount(view.servedHtmlMarkdownPreference)}; {text.classUnclassed} {formatCount(view.servedHtmlUnclassed)})</li>
          <li>{text.agentRequests}: {formatCount(view.agentHtmlRequests)}</li>
          <li>{text.hitShare}: {view.hitSharePercent === null ? "n/a" : `${view.hitSharePercent}%`}. <span class="note">{text.hitShareNote}</span></li>
          <li>{text.invalidated}: {formatCount(view.invalidatedUnsafe)}. <span class="note">{text.invalidatedNote}</span></li>
          <li>{text.freshBodyChanged}: {formatCount(view.freshBodyChanged)}. <span class="note">{text.freshBodyChangedNote}</span></li>
        </ul>
        <ul class="report-list" data-testid="html-cache-shadow" aria-label={text.shadow}>
          <li>{text.shadowSampled}: {formatCount(view.shadowSampled)}</li>
          <li>{text.shadowWouldServe}: {formatCount(view.wouldServeHtml)}{#if view.wouldServePercent !== null} ({view.wouldServePercent}% of {formatCount(view.shadowSampled)} sampled){/if}</li>
          <li>{text.shadowDiffers}: {formatCount(view.wouldServeBodyDiffers)}</li>
        </ul>
        {#if view.wouldFallthroughs.length > 0}
          <table class="data-inline report-table">
            <caption>{text.shadowReasons}</caption>
            <thead><tr><th scope="col">{text.reason}</th><th scope="col" class="num">{text.count}</th></tr></thead>
            <tbody>
              {#each view.wouldFallthroughs as row (row.name)}
                <tr><td><code>{row.name}</code></td><td class="num">{formatCount(row.count)}</td></tr>
              {/each}
            </tbody>
          </table>
        {/if}
      {/if}
      {#if servesFromStore(view.mode)}
        {#if view.htmlFallthroughs.length > 0}
          <table class="data-inline report-table">
            <caption>{text.htmlFallthroughs}</caption>
            <thead><tr><th scope="col">{text.reason}</th><th scope="col" class="num">{text.count}</th></tr></thead>
            <tbody>
              {#each view.htmlFallthroughs as row (row.name)}
                <tr><td><code>{row.name}</code></td><td class="num">{formatCount(row.count)}</td></tr>
              {/each}
            </tbody>
          </table>
        {/if}
        <p class="note" data-testid="html-cache-cookie-names">{text.blockingCookies}</p>
      {/if}
      {#if servesFromStore(view.mode) || view.stored > 0}
        <ul class="report-list" data-testid="html-cache-engine">
          <li>{text.stored}: {formatCount(view.stored)}. <span class="note">{text.storedNote}</span></li>
          <li>{text.removed}: {formatCount(view.removed)} ({text.removedOnRefusal}: {formatCount(view.removedOnRefusal)})</li>
          <li>{text.purgeRaceRefused}: {formatCount(view.purgeRaceRefused)}</li>
          <li>{text.restoreSkipped}: {formatCount(view.restoreSkipped)}</li>
          <li>{text.notifySent}: {formatCount(view.notifySent)}; {text.notifyLimited}: {formatCount(view.notifyLimited)}</li>
          <li>{text.markdownServed}: {formatCount(view.markdownServed)}; {text.markdownNotModified}: {formatCount(view.markdownNotModified)}</li>
          {#if view.markdownServedBr + view.markdownServedGzip + view.markdownServedIdentity > 0}
            <li>{text.markdownCodings}: {text.markdownBr} {formatCount(view.markdownServedBr)}; {text.markdownGzip} {formatCount(view.markdownServedGzip)}; {text.markdownIdentity} {formatCount(view.markdownServedIdentity)}</li>
          {/if}
          {#if view.encodedCopyMissing + view.encodedCopyUnbound + view.compressDemandSent > 0}
            <li>{text.encodedCopies}: {text.encodedMissing} {formatCount(view.encodedCopyMissing)}; {text.encodedUnbound} {formatCount(view.encodedCopyUnbound)}; {text.compressDemands} {formatCount(view.compressDemandSent)}</li>
          {/if}
          {#if view.codedFallback > 0}
            <li>{text.codedFallback}: {formatCount(view.codedFallback)}</li>
          {/if}
        </ul>
        {#if unconditional}
          <ul class="report-list" data-testid="html-cache-unconditional-markdown" aria-label={mdText.heading}>
            <li><strong>{mdText.heading}</strong>: {formatCount(unconditional.total)}{#if unconditional.hitPercent !== null}; {mdText.hitRate} {unconditional.hitPercent}%{/if}{#if unconditional.missNoCopyPerThousand !== null}; {mdText.missNoCopyRate}: {unconditional.missNoCopyPerThousand}{/if}</li>
            <li>{mdText.hit}: {formatCount(unconditional.hit)}; {mdText.missNoCopy}: {formatCount(unconditional.missNoCopy)}; {mdText.missNoPage}: {formatCount(unconditional.missNoPage)}; {mdText.missStalePage}: {formatCount(unconditional.missStalePage)}; {mdText.excluded}: {formatCount(unconditional.excluded)}</li>
            {#if unconditional.unmapped > 0}<li>{mdText.unmapped}: {formatCount(unconditional.unmapped)}</li>{/if}
            <li class="note">{mdText.note}</li>
          </ul>
        {/if}
        {#if view.storeRefusals.length > 0}
          <table class="data-inline report-table">
            <caption>{text.storeRefusals}</caption>
            <thead><tr><th scope="col">{text.reason}</th><th scope="col" class="num">{text.count}</th></tr></thead>
            <tbody>
              {#each view.storeRefusals as row (row.name)}
                <tr><td><code>{row.name}</code></td><td class="num">{formatCount(row.count)}</td></tr>
              {/each}
            </tbody>
          </table>
        {/if}
        {#if view.fallthroughs.length > 0}
          <table class="data-inline report-table">
            <caption>{text.fallthroughs}</caption>
            <thead><tr><th scope="col">{text.reason}</th><th scope="col" class="num">{text.count}</th></tr></thead>
            <tbody>
              {#each view.fallthroughs as row (row.name)}
                <tr><td><code>{row.name}</code></td><td class="num">{formatCount(row.count)}</td></tr>
              {/each}
            </tbody>
          </table>
        {/if}
      {/if}
      <ul class="report-list" data-testid="html-cache-totals">
        <li>{text.evaluated}: {formatCount(view.evaluated)}</li>
        <li>{text.wouldStore}: {formatCount(view.wouldStore)}{#if view.wouldStorePercent !== null}{" "}({view.wouldStorePercent}%){/if}</li>
        <li>{text.refused}: {formatCount(view.refused)}</li>
        {#if view.unavailable > 0}<li>{text.unavailableCount}: {formatCount(view.unavailable)}</li>{/if}
      </ul>
      {#if view.reasons.length > 0}
        <table class="data-inline report-table" data-testid="html-cache-reasons">
          <caption>{text.reasons}</caption>
          <thead><tr><th scope="col">{text.reason}</th><th scope="col" class="num">{text.count}</th></tr></thead>
          <tbody>
            {#each view.reasons as row (row.name)}
              <tr><td><code>{row.name}</code></td><td class="num">{formatCount(row.count)}</td></tr>
            {/each}
          </tbody>
        </table>
      {/if}
      {#if view.lookupReasons.length > 0}
        {#if view.refusedForLookupReasons > 0}
          <p class="note" data-testid="html-cache-refused-lookup-reasons">{text.refusedForLookupReasons}: {formatCount(view.refusedForLookupReasons)}</p>
        {/if}
        <table class="data-inline report-table" data-testid="html-cache-lookup-reasons">
          <caption>{text.lookupReasons}</caption>
          <thead><tr><th scope="col">{text.reason}</th><th scope="col" class="num">{text.lookupCount}</th></tr></thead>
          <tbody>
            {#each view.lookupReasons as row (row.name)}
              <tr><td><code>{row.name}</code></td><td class="num">{formatCount(row.count)}</td></tr>
            {/each}
          </tbody>
        </table>
        <p class="note" data-testid="html-cache-lookup-note">{text.lookupReasonsNote}</p>
      {/if}
    {/if}
    {#if latencySince !== undefined}
      <HtmlCacheLatencyCard sinceMs={latencySince} />
    {/if}
  </section>
{/if}

<style>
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
  .report-table code {
    overflow-wrap: anywhere;
  }
</style>

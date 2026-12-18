<!--
  SPDX-License-Identifier: Apache-2.0
  Copyright (c) 2024-2026 We-Amp B.V.
-->

<script module lang="ts">
  import { LIVE_POLL_SECONDS, liveSeries, pushSample, SAVINGS_GROUP, SAVINGS_SERIES } from "$lib/utils/live-series";
  import { tick } from "svelte";
  import { router } from "$lib/router.svelte";
  import SnippetBlock from "$lib/SnippetBlock.svelte";

  // Registered once per tab: the store survives navigating between console
  // pages; a reload starts afresh. Nothing is persisted.
  liveSeries.register(SAVINGS_GROUP, SAVINGS_SERIES);
</script>

<script lang="ts">
  import { wholeServerReach } from "$lib/whole-server-reach.svelte";
  import { openHref } from "$lib/utils/whole-server-reach";
  import { liveSavingsFamilies } from "$lib/utils/graphs-curated";
  import { nameSegments } from "$lib/utils/stat-table";
  // Savings: "how much am I saving?" -- first what was delivered (the sizes
  // of optimized responses, counted each time one is sent), then the module's
  // savings at rewrite time and the optimizer's own cache-serve figures, each
  // labelled for what it is and never silently added together, plus a live
  // chart accumulated from the poll this page already runs.
  import { usePolling } from "$lib/api/polling.svelte";
  import { isBusyAnswer } from "$lib/api/poller";
  import LoadError from "$lib/LoadError.svelte";
  import { isConnectionFailure } from "$lib/api/connection";
  import { ApiError } from "$lib/api/client";
  import type { StatsResponse } from "$lib/api/types";
  import { num, type AlertSnapshot } from "$lib/alerts";
  import CopyText from "$lib/CopyText.svelte";
  import PageHeader from "$lib/PageHeader.svelte";
  import ScopeChip from "$lib/ScopeChip.svelte";
  import RefreshNotice from "$lib/RefreshNotice.svelte";
  import TimeSeriesChart from "$lib/TimeSeriesChart.svelte";
  import { mergeSavings, SAVINGS_LOG_VARIABLES, savingsFromLog } from "$lib/utils/savings-history";
  import { dashArray, seriesToken } from "$lib/utils/chart-style";
  import { bytesRateTicks, chartWindowLabel } from "$lib/utils/chart-summary";
  import { formatBytes, formatCount, formatCountOf, formatIsoTitle, formatPercent, formatSignedBytes, formatSignedBytesRate } from "$lib/utils/format";
  import {
    deliveredFamilies,
    deliveredFamily,
    deliveredWindow,
    requestsAvoided,
    sizesText,
    smallerText,
    windowLine,
    type DeliveredFamilyKey,
  } from "$lib/utils/delivered";
  import { graphsView, isGraphsAbsent, isStatisticsLogOff, type GraphsView } from "$lib/utils/graphs-view";
  import { useConsole } from "$lib/api/context";
  import {
    availabilityText,
    MIN_OPTIMIZER_VERSION,
    moduleSummary,
    overviewScopeLine,
    sampleOverview,
    toSnapshot,
    variablesOf,
  } from "$lib/utils/overview";
  import {
    daemonSavedRaw,
    moduleSavedRaw,
    moduleSavingsByType,
    moduleSavingsTotal,
    notYetOptimized,
    optimizedCopyHitRate,
    savingsSplit,
    servedOptimizedText,
    SPLIT_PART,
    splitSummaryText,
  } from "$lib/utils/savings";
  import { COLUMNS, REWRITE_TIME_NOTE, TERMS, capitalize } from "$lib/data/terms";
  import { LEAD_QUALIFIER, leadSavings, SAVINGS_QUALIFIER, serveSavingsView, togetherText, unsplitText, UNSPLIT_SHOWN_BYTES } from "$lib/utils/serve-savings";
  import { SPLIT_TEXT } from "$lib/data/split-text";
  import SavingsSplitLine from "$lib/SavingsSplitLine.svelte";
  import { activeLensHost } from "$lib/host-lens.svelte";
  import { consoleHostName, hostRow, hostSavingsView, siteRow } from "$lib/utils/host-savings";
  import { sinceLabel, sinceSentence } from "$lib/utils/since";
  import { globalConsoleHref } from "$lib/utils/urls-api";
  import { scopeChipShown } from "$lib/utils/scope-chip";
  import { toRatesPerSecond } from "$lib/utils/graph-series";
  import { ALREADY_GOOD, NOT_OPTIMIZED, reasonCount, reasonRows } from "$lib/utils/not-optimized";
  import { optionValue, parseConfigText, type ParsedConfig } from "$lib/utils/config-text";

  const { api, scope, lens } = useConsole();

  // Latest good module statistics and latest settled optimizer view, so one
  // failed or busy refresh does not blank what the page already shows.
  let lastModule = $state<StatsResponse | null>(null);
  let daemonView = $state<AlertSnapshot | null>(null);
  let updatedAt = $state<number | null>(null);
  // The configuration, read once and only when a reason names a setting, so
  // its current value (not set: the module default) can stand next to the fix.
  let config = $state<ParsedConfig | null>(null);
  let configAsked = false;
  // The statistics log, for the delivered figures over recorded history: read
  // inside the poll, at most every five minutes (it gains a sample every few minutes).
  const LOG_REFETCH_MS = 5 * 60_000;
  const HISTORY_NOTE =
    "From the statistics log, which also covers the time before a restart. It holds a limited history, so the span is the one it covers now.";
  let logView = $state<GraphsView | null>(null);
  let logFetchedAt = 0;
  // False until the first history read has answered, however it answered:
  // only that first read's space is held on the card.
  let logSettled = $state(false);
  /** The last history read failed for a reason other than "off" or "absent". */
  let logFailed = $state(false);

  async function readLog(): Promise<void> {
    if (Date.now() - logFetchedAt < LOG_REFETCH_MS) return;
    // Recorded before the read: a missing endpoint is not asked again on every poll.
    logFetchedAt = Date.now();
    let answered = true;
    try {
      logView = graphsView(await api.getGraphs({ end: Date.now() }, SAVINGS_LOG_VARIABLES));
      logFailed = false;
    } catch (e) {
      // The module refuses the read while it writes no statistics log (the
      // default): say how to get one. No endpoint at all: say nothing. Busy
      // (another reader holds it) is no answer yet, not a failure: with no
      // history yet the next poll asks again. Any other failure keeps what
      // was read before and says so under the chart.
      if (e instanceof Error && isStatisticsLogOff(e)) logView = { kind: "no-log" };
      else if (e instanceof Error && isGraphsAbsent(e)) logView = { kind: "absent", detail: "" };
      else if (e instanceof Error && isBusyAnswer(e)) {
        if (logView === null) {
          answered = false;
          logFetchedAt = 0;
        }
      } else logFailed = logView?.kind !== "data";
    } finally {
      if (answered) logSettled = true;
    }
  }

  // Per-sample bookkeeping runs inside the fetcher, not in an $effect (same
  // contract as the Overview page): each sample appends to the live series
  // and throws exactly when the module read itself lost the connection.
  // This page shows no findings, so its sample leaves the message log alone.
  // A section= link names the holding-back card, and reason= one of its rows:
  // brought into view once the first answer has rendered.
  const linkedSection = router.params.get("section");
  const linkedReason = router.params.get("reason");
  let scrollPending = linkedSection === "holding-back";
  async function scrollToReasonWhenRendered(): Promise<void> {
    for (let i = 0; i < 3 && poll.loading; i++) await tick();
    await tick();
    const row = linkedReason === null ? null : document.getElementById(`reason-${linkedReason}`);
    (row ?? document.getElementById("savings-holding-back"))?.scrollIntoView({ block: "start" });
  }

  const poll = usePolling(
    () =>
      sampleOverview(api, Date.now, { messages: false }).then((sample) => {
        const snap = toSnapshot(sample, daemonView);
        // Not awaited: the history is an extra line on one card, and the page
        // must not wait for it to show its figures.
        if (sample.module.ok) void readLog();
        // The stamp is the age of the module figures: a sample whose module
        // read failed does not move it.
        if (sample.module.ok) {
          lastModule = sample.module.data;
          updatedAt = sample.at;
          if (scrollPending) {
            scrollPending = false;
            void scrollToReasonWhenRendered();
          }
          const v = variablesOf(lastModule);
          if (!configAsked && NOT_OPTIMIZED.some((r) => r.option && (reasonCount(v, r.counter) ?? 0) > 0)) {
            configAsked = true;
            // The text in effect (the server sends both); a value is shown only from a cleanly parsed text.
            api.getConfig().then((c) => {
              const parsed = parseConfigText(c.effective_config ?? c.config);
              if (parsed.structured) config = parsed;
            }, () => {});
          }
        }
        if (snap.daemon !== "transient" || daemonView === null) daemonView = snap;
        // The hosts the optimizer served feed the lens (the best-ranked source).
        lens.observe(hostSavingsView(snap.daemonStats?.serve_savings_by_host)?.hosts.map((r) => r.host) ?? [], 0);
        const moduleRaw =
          sample.module.ok && sample.module.data.variables
            ? moduleSavedRaw(variablesOf(sample.module.data))
            : null;
        const optimizerRaw = snap.daemonStats ? daemonSavedRaw(snap.daemonStats.serve_savings) : null;
        // Delivered by this server's own rewriting; no value from a module that does not count it.
        const sent =
          sample.module.ok && sample.module.data.variables
            ? deliveredFamily(variablesOf(sample.module.data), "module")
            : null;
        const counts = sent !== null && sent.reported;
        // Gap-aware: a paused tab or a long backoff breaks the line.
        pushSample(
          liveSeries,
          SAVINGS_GROUP,
          sample.at / 1000,
          [moduleRaw, optimizerRaw, counts ? sent.total.original : null, counts ? sent.total.sent : null],
          LIVE_POLL_SECONDS,
        );
        if (!sample.module.ok) {
          const status = sample.module.error instanceof ApiError ? sample.module.error.status : null;
          if (isConnectionFailure("/stats_json", status)) throw sample.module.error;
        }
        return sample;
      }),
    LIVE_POLL_SECONDS * 1000,
  );

  let moduleError = $derived.by(() => {
    if (poll.error) return poll.error;
    const m = poll.data?.module;
    return m && !m.ok ? m.error : null;
  });
  let vars = $derived(lastModule ? variablesOf(lastModule) : null);
  let summary = $derived(vars ? moduleSummary(vars) : null);
  let rows = $derived(vars ? moduleSavingsByType(vars) : null);
  let total = $derived(rows ? moduleSavingsTotal(rows) : null);
  let delivered = $derived(vars ? deliveredFamilies(vars) : null);
  let historyWindow = $derived(deliveredWindow(logView));
  // The history's lines most likely repeat the types counted since the restart.
  let reserveLines = $derived.by(() => {
    const lines = (delivered ?? []).filter((f) => f.total.counted).map((f) => `${f.label}: ${windowLine(f)}`);
    return lines.length > 0 ? lines : ["\u00a0"];
  });
  let avoided = $derived(vars ? requestsAvoided(vars) : []);
  let hitRate = $derived(vars ? optimizedCopyHitRate(vars) : null);
  let reasons = $derived(reasonRows(vars, updatedAt ?? undefined, NOT_OPTIMIZED));
  let good = $derived(reasonRows(vars, updatedAt ?? undefined, ALREADY_GOOD) ?? []);
  let serveView = $derived(serveSavingsView(daemonView?.daemonStats?.serve_savings));
  // What the optimizer's figure leads with: optimization where it splits its savings.
  let lead = $derived(leadSavings(serveView?.total ?? null));
  /** "Not yet attributed" beside an optimization-led headline, from 1 KB either way (as in the split line); null below. */
  let leadUnsplit = $derived.by(() => {
    const split = lead?.kind === "optimization" ? lead.total.split : null;
    if (split === null || split.coverage >= 1) return null;
    return Math.abs(split.unsplit) >= UNSPLIT_SHOWN_BYTES || split.unsplitOver > 0 ? unsplitText(split) : null;
  });
  // Serve savings per host: the lens host on the whole-server console, the
  // console's own host on a per-vhost one (never a lens there).
  let byHost = $derived(hostSavingsView(daemonView?.daemonStats?.serve_savings_by_host));
  let lensHost = $derived(activeLensHost(scope, lens));
  let scopeLine = $derived(overviewScopeLine(scope.isGlobal, scope.config, lensHost));
  let ownHost = $derived(scope.isGlobal ? null : consoleHostName(scope.host));
  // The lens host's row on the whole-server console; on a per-vhost one the
  // row the module marks for it (or, from an older module, the row of the
  // console's own name) -- labelled with that row's own name.
  let site = $derived(scope.isGlobal ? null : siteRow(byHost, ownHost));
  let focusRow = $derived(lensHost !== null ? hostRow(byHost, lensHost) : (site?.row ?? null));
  let focusHost = $derived(lensHost ?? site?.host ?? null);
  let optimizerRaw = $derived(daemonSavedRaw(daemonView?.daemonStats?.serve_savings));
  let optimizerRegressed = $derived(optimizerRaw !== null && optimizerRaw < 0);
  // Each card states its own time base: module counters restart with the
  // web server, optimizer counters with the optimizer. A start of 0 or less
  // is "unknown", never the epoch.
  let sampleAt = $derived(poll.data?.at ?? null);
  let moduleStart = $derived.by(() => {
    const v = vars === null ? undefined : num(vars, "process_start_ms");
    return v !== undefined && v > 0 ? v : null;
  });
  let optimizerStart = $derived.by(() => {
    const v = num(daemonView?.daemonStats ?? null, "started_at_ms");
    return v !== undefined && v > 0 ? v : null;
  });
  let moduleSince = $derived(sampleAt !== null ? sinceLabel(moduleStart, sampleAt) : null);
  let optimizerSince = $derived(sampleAt !== null ? sinceLabel(optimizerStart, sampleAt) : null);
  let moduleScopeLabel = $derived<"this host" | "whole server">(scope.isGlobal ? "whole server" : "this host");
  // The module's rewrites do not follow the host lens; the optimizer card's
  // totals cover the whole server (its host row says "this host" itself).
  let moduleChip = $derived(scopeChipShown(scope.isGlobal, scope.isGlobal, lensHost !== null));
  let optimizerChip = $derived(scopeChipShown(true, scope.isGlobal, lensHost !== null));
  let wholeServerHref = $derived(openHref(globalConsoleHref(api.basePath, "#/savings"), wholeServerReach.state));
  let split = $derived(
    savingsSplit(daemonView?.daemonStats?.serve_savings, daemonView?.daemonStats?.verdicts),
  );
  let pending = $derived(notYetOptimized(daemonView?.daemonStats ?? null));
  let encodingsNote = $derived.by(() => {
    if (!split.some((s) => s.totalServes > 0)) return null;
    if (!split.some((s) => s.encodingsKnown)) {
      return "Compressed copies: no data (this optimizer version does not report them).";
    }
    const encodedServes = split.reduce((acc, s) => acc + s.segments[2].count, 0);
    if (encodedServes === 0) {
      return "Compressed copies are stored but not served by this server; compression happens downstream.";
    }
    return null;
  });
  // The optimizer's savings per host: its own card on the whole-server
  // console, beside the optimizer card, while no host lens narrows the page.
  let hostTable = $derived(
    scope.isGlobal &&
      lensHost === null &&
      daemonView?.daemon === "ok" &&
      !daemonView.daemonStatsUnsupported &&
      serveView !== null &&
      serveView.total !== null &&
      byHost !== null &&
      byHost.hosts.length > 0
      ? byHost
      : null,
  );
  let availability = $derived(daemonView && daemonView.daemon !== "ok" ? availabilityText(daemonView.daemon) : null);

  // A share of a counter that restarted minutes ago says nothing yet: the
  // figure stays, the percentage gives way to these words.
  const TOO_EARLY = TERMS.tooEarly;

  // A family whose counters all read zero has sent nothing yet: said in
  // words, never as a row of zeros or a 0%.
  const NOTHING_SENT: Record<DeliveredFamilyKey, string> = {
    module:
      "No optimized image, stylesheet or script sent yet. These counters start again from zero when the web server restarts or reloads, and grow with the first optimized responses sent.",
    "optimizer-cache": "Nothing sent from the optimizer's cache yet.",
  };
  // Without an optimizer nothing is ever answered from its cache: "yet" would promise something.
  const NO_OPTIMIZER = "No optimizer is configured on this server, so nothing is answered from the optimizer's cache and this stays empty.";
  let nothingSent = $derived<Record<DeliveredFamilyKey, string>>({
    ...NOTHING_SENT,
    "optimizer-cache":
      daemonView?.daemon === "not-configured" || daemonView?.daemon === "unsupported" ? NO_OPTIMIZER : NOTHING_SENT["optimizer-cache"],
  });
  const SIZES_BASIS: Record<DeliveredFamilyKey, string> = {
    module: "Sizes before compression.",
    "optimizer-cache":
      `Where a stored compressed copy was sent, both sizes are after compression and the original's is approximate. The optimizer's own figures for these responses are under ${TERMS.countedByOptimizer}; the two are not added together.`,
  };

  const NO_TRAFFIC: Record<string, string> = {
    css: "No CSS seen yet.",
    js: "No JavaScript seen yet.",
    image: "No images seen yet.",
  };

  function toggleAutoRefresh() {
    if (poll.autoRefresh) poll.stop();
    else poll.start();
  }

  const CHART_LABELS: Record<string, string> = {
    "module.bytes_saved": TERMS.rewriteTimeSavings,
    "optimizer.bytes_saved": TERMS.countedByOptimizer,
  };

  function latestSeriesValue(data: ReadonlyArray<number | null>): string {
    for (let i = data.length - 1; i >= 0; --i) {
      const v = data[i];
      if (v !== null && Number.isFinite(v)) return formatSignedBytesRate(v);
    }
    return "—";
  }

  /** a - b where both have a value, else a gap. */
  const difference = (a: ReadonlyArray<number | null>, b: ReadonlyArray<number | null>): (number | null)[] =>
    a.map((v, i) => {
      const w = b[i];
      return v === null || w === null || w === undefined ? null : v - w;
    });

  let chartView = $derived.by(() => {
    // Re-derive after each completed sample; the store itself is not reactive.
    const sampled = poll.data;
    const live = liveSeries.get(SAVINGS_GROUP);
    if (sampled === undefined && live === null) return null;
    // The logged history first, so the chart draws on the first visit.
    const view = mergeSavings(savingsFromLog(logView, liveSavingsFamilies(vars)), live);
    if (view.timestamps.length < 2) return null;
    // Bytes saved per second: the rate view divides by the seconds between
    // samples, so poll-spacing jitter is not a chart artefact.
    const rate = (name: string) => toRatesPerSecond(view.timestamps, view.series[view.names.indexOf(name)] ?? []);
    return {
      timestamps: view.timestamps,
      series: [
        ...Object.keys(CHART_LABELS).map((name) => ({ label: CHART_LABELS[name], data: rate(name) })),
        // Delivered: the rate of the originals minus the rate of what was
        // sent, each a counter that only grows. The difference is negative
        // while responses go out larger than their originals; a cumulative
        // saving would lose those intervals as counter resets.
        {
          label: TERMS.savedByModule,
          data: difference(rate("module.delivered_original"), rate("module.delivered_sent")),
        },
      ],
    };
  });
</script>

<div class="page">
  <PageHeader
    title="Savings"
    {updatedAt}
    refresh={{
      autoRefresh: poll.autoRefresh,
      intervalMs: 5000,
      onToggle: toggleAutoRefresh,
      // The optimizer not answering is a notice on this page, so it is part of the answer.
      onRefresh: () => poll.refresh(),
      failedParts: () => [moduleError, daemonView?.daemon === "unreachable"],
    }}
  />
  <p class="note scope-line" data-testid="savings-scope"><CopyText text={scopeLine} /></p>
  {#if poll.loading}
    <p class="loading">Loading savings…</p>
  {:else}
    <!-- Two columns where the per-host table fills the space under the
         module card; without it the two cards stack, each as wide as the page. -->
    {#if delivered}
      <section class="card delivered-card reads-across-container" data-testid="savings-delivered-card" aria-labelledby="savings-delivered-heading">
        <h2 class="card-title" id="savings-delivered-heading">What visitors received <ScopeChip label={moduleScopeLabel} shown={moduleChip} /></h2>
        <p class="note" data-testid="savings-delivered-intro">
          The sizes of optimized images, stylesheets and scripts, counted each time one is sent, from the cache as well.
          A response answered by a browser cache or by a cache in front of this server is not counted.
        </p>
        <div class="families">
          {#each delivered as family (family.key)}
            <div class="family" data-testid="savings-delivered-{family.key}">
              <h3 class="minor-title">{family.label}</h3>
              <!-- The definition is text, not a tooltip: keyboard and touch readers see it too. -->
              <p class="note" data-testid="savings-delivered-{family.key}-definition">{family.definition}</p>
              {#if !family.reported}
                <p class="note" data-testid="savings-delivered-{family.key}-unreported">This module version does not count these sizes.</p>
              {:else if !family.total.counted}
                <p class="note" data-testid="savings-delivered-{family.key}-empty">{nothingSent[family.key]}</p>
              {:else}
                <dl class="figures">
                  <div class="figure">
                    <dt class="metric-label">{COLUMNS.saved}</dt>
                    <dd class="metric-value num" data-testid="savings-delivered-{family.key}-total">
                      {formatSignedBytes(family.total.saved)}
                      <span class="detail metric-context"
                        >{#if moduleSince?.warming}{sizesText(family.total)}; {TOO_EARLY}{:else}{smallerText(family.total)} · {sizesText(family.total)}{/if}</span
                      >
                    </dd>
                  </div>
                </dl>
                {#if family.anyLarger}
                  <p class="note" data-testid="savings-delivered-{family.key}-larger">
                    At least one type was sent larger than its originals; that counts as a negative saving here.
                  </p>
                {/if}
                <!-- Five columns are wider than a phone: the table scrolls inside its own named region, not the page. -->
                <!-- svelte-ignore a11y_no_noninteractive_tabindex -->
                <div class="table-scroll" role="region" aria-label="Sizes, {family.label}" tabindex="0">
                <table class="data-inline breakdown reads-across" data-testid="savings-delivered-{family.key}-table" aria-label="{family.label}, by type">
                  <thead>
                    <tr><th scope="col">{COLUMNS.type}</th><th scope="col">{COLUMNS.original}</th><th scope="col">{COLUMNS.sent}</th><th scope="col">{COLUMNS.saved}</th><th scope="col">{COLUMNS.savedPercent}</th></tr>
                  </thead>
                  <tbody>
                    {#each family.rows as row (row.key)}
                      <tr>
                        <th scope="row">{row.label}</th>
                        {#if row.counted}
                          <td class="num">{formatBytes(row.original)}</td>
                          <td class="num">{formatBytes(row.sent)}</td>
                          <td class="num">{formatSignedBytes(row.saved)}</td>
                          <td class="num">{moduleSince?.warming ? "too early" : smallerText(row)}</td>
                        {:else}
                          <td class="num">—</td>
                          <td class="num">—</td>
                          <td class="num">—</td>
                          <td class="num">none sent yet</td>
                        {/if}
                      </tr>
                    {/each}
                  </tbody>
                </table>
                </div>
                <p class="note" data-testid="savings-delivered-{family.key}-basis">{SIZES_BASIS[family.key]}</p>
              {/if}
            </div>
          {/each}
        </div>
        <p class="since" data-testid="since-delivered" title={moduleSince?.iso ?? undefined}>
          {sinceSentence(moduleSince, "web server", sampleAt ?? Date.now())}
          {#if moduleSince?.warming}<span class="badge badge-outline-warning" data-testid="warming-pill">{TERMS.tooEarly}</span>{/if}
        </p>
        <!-- The history is read beside the poll, so it arrives after the card
             paints. While that first read is in flight its space is held: an
             invisible stand-in for the history (a heading, the lines the
             figures above would give, the note) shares one grid cell with
             whatever arrives, so the card does not grow when it does. Once the
             read has answered, however it answered, the stand-in is gone and
             what arrived (or nothing) takes its own height. The stand-in's
             words are drawn by CSS from data-text, so they are not part of the
             card's text. -->
        <div class="history-slot" data-testid="savings-delivered-history-slot">
          {#if !logSettled}
            <div class="history history-reserve" aria-hidden="true" data-testid="savings-delivered-history-reserve">
              <p class="minor-title" data-text="About 1 h 40 min of recorded history"></p>
              {#each reserveLines as line, i (i)}
                <p class="note num" data-text={line}></p>
              {/each}
              <p class="note" data-text={HISTORY_NOTE}></p>
            </div>
          {/if}
          {#if historyWindow.kind === "data"}
            <div class="history" data-testid="savings-delivered-window" title="{formatIsoTitle(historyWindow.fromMs)} to {formatIsoTitle(historyWindow.toMs)}">
              <h3 class="minor-title">{historyWindow.spanText} of recorded history</h3>
              {#each historyWindow.families as family (family.key)}
                {#if family.total.counted}
                  <p class="note num" data-testid="savings-delivered-window-{family.key}">{family.label}: {windowLine(family)}</p>
                {/if}
              {/each}
              <p class="note">{HISTORY_NOTE}</p>
            </div>
          {:else if historyWindow.kind === "no-log"}
            <p class="note" data-testid="savings-delivered-no-log">
              No recorded history: statistics logging is off or has not written yet. With <code>StatisticsLogging on</code>
              and a log directory (<code>LogDir</code>), this card also shows these figures over the history the log holds,
              restarts included.
            </p>
          {/if}
        </div>
        {#if avoided.length > 0}
          <p class="note" data-testid="savings-requests-avoided">
            Requests avoided (these save requests, not bytes): {avoided.map((a) => `${formatCount(a.count)} ${a.text}`).join(" · ")}
          </p>
        {/if}
      </section>
    {/if}
    <div class="cards" class:paired={hostTable !== null}>
      <section class="card reads-across-container" data-testid="savings-module-card" aria-labelledby="savings-module-heading">
        <h2 class="card-title" id="savings-module-heading">{TERMS.rewriteTimeSavings} <ScopeChip label={moduleScopeLabel} shown={moduleChip} /></h2>
        {#if rows && total && summary}
          <RefreshNotice error={moduleError} {updatedAt} nextAt={poll.nextAt} />
          <p class="note" data-testid="savings-module-note">
            {REWRITE_TIME_NOTE}{#if rows.some((r) => r.key === "js_inline")}{" "}Here inline scripts have their own row.{/if} What visitors received is under {TERMS.savedByModule}.
          </p>
          {#if summary.active || total.saved > 0}
            <dl class="figures">
              <div class="figure">
                <dt class="metric-label">{TERMS.rewriteTimeSavings}</dt>
                <dd class="metric-value num" data-testid="savings-module-total">
                  {formatBytes(total.saved)}
                  {#if total.percent !== null}
                    <span class="detail metric-context"
                      >{#if moduleSince?.warming}of {formatBytes(total.original)}; {TOO_EARLY}{:else}{formatPercent(total.percent, total.saved)} of {formatBytes(total.original)}{/if}</span
                    >
                  {/if}
                </dd>
              </div>
            </dl>
            <p class="since" data-testid="since-module" title={moduleSince?.iso ?? undefined}>
              {sinceSentence(moduleSince, "web server", sampleAt ?? Date.now())}
              {#if moduleSince?.warming}<span class="badge badge-outline-warning" data-testid="warming-pill">{TERMS.tooEarly}</span>{/if}
            </p>
            {#if rows.some((row) => row.regressed)}
              <p class="note" data-testid="savings-module-regression">
                At least one content type came out larger than the original; those bytes
                count as no net savings above.
              </p>
            {/if}
            <table class="data-inline breakdown reads-across" data-testid="savings-module-table" aria-label="{TERMS.rewriteTimeSavings}, by type">
              <thead>
                <tr><th scope="col">{COLUMNS.type}</th><th scope="col">{COLUMNS.saved}</th><th scope="col">{COLUMNS.original}</th><th scope="col">{COLUMNS.savedPercent}</th></tr>
              </thead>
              <tbody>
                {#each rows as row (row.key)}
                  <tr>
                    <th scope="row">{row.label}</th>
                    <td class="num">{formatBytes(row.saved)}{#if row.regressed} <span class="note">(no net savings)</span>{/if}</td>
                    <td class="num">{formatBytes(row.original)}</td>
                    <td class="num">{formatPercent(row.percent, row.saved)}</td>
                  </tr>
                {/each}
              </tbody>
            </table>
          {:else}
            <div class="onboarding" data-testid="savings-empty">
              <p class="onboarding-title">No traffic yet.</p>
              <p>Once this web server serves pages, this page shows what the module's
                rewriting and the optimizer's cache save.</p>
            </div>
          {/if}
        {:else if moduleError}
          <LoadError
            error={moduleError}
            noun="the module statistics"
            onretry={() => poll.refresh()}
            testid="savings-module-error"
          />
        {/if}
        <p class="more"><a href="#/statistics">All statistics</a></p>
      </section>

      <!-- What is holding savings back: one row per reason, with its fix. A
           section= link (the Overview's line, the unusable-resources tile)
           brings it, or one of its rows, into view. -->
      {#if reasons}
        <section class="card reads-across-container" id="savings-holding-back" data-testid="savings-holding-back" aria-labelledby="savings-holding-back-heading">
          <h2 class="card-title" id="savings-holding-back-heading" data-page-focus={linkedSection === "holding-back" ? "" : undefined}>What is holding savings back</h2>
          {#if reasons.length > 0}
            <ul class="reasons" data-testid="savings-reasons">
              {#each reasons as { reason, count } (reason.counter)}
                <li id="reason-{reason.id}" data-testid="reason-{reason.id}">
                  <span class="reason">{reason.label} <span class="num">{formatCount(count)}</span></span>
                  <span class="note"
                    >{reason.fix}{#if reason.option && config}{" "}Now: {reason.option[0]}
                      {optionValue(config, reason.option[0]) ?? `${reason.option[1]} (default)`}.{/if}</span
                  >
                  {#if reason.snippets}
                    <SnippetBlock id="reason-fix-{reason.id}" snippets={reason.snippets} />
                  {/if}
                  {#if reason.logs}
                    <a href="#/logs?source=module&level=warning&q={encodeURIComponent(reason.logs)}" data-testid="reason-logs-{reason.id}">Which resources</a>
                  {/if}
                </li>
              {/each}
            </ul>
          {:else}
            <p class="note" data-testid="savings-reasons-none">None counted since the web server started.</p>
          {/if}
          {#if good.length > 0}
            <p class="note" data-testid="savings-reasons-good">
              Nothing to do (already good): {good.map((g) => `${g.reason.label}: ${formatCount(g.count)}`).join(" · ")}
            </p>
          {/if}
        </section>
      {/if}

      <section
        class="card optimizer-card reads-across-container"
        class:card-muted={!scope.isGlobal && focusRow === null}
        data-testid="savings-optimizer-card"
        aria-labelledby="savings-optimizer-heading"
      >
        <h2 class="card-title" id="savings-optimizer-heading">{TERMS.countedByOptimizer} <ScopeChip label="whole server" shown={optimizerChip} /></h2>
        {#if !scope.isGlobal && focusRow === null}
          <p class="note" data-testid="optimizer-scope-note">
            The optimizer serves all hosts, so these are whole-server figures. Per-host figures are on the
            {#if wholeServerHref}<a href={wholeServerHref}>whole-server console</a>{:else}whole-server console{/if}.
          </p>
        {/if}
        {#if focusHost !== null && daemonView?.daemon === "ok" && !daemonView.daemonStatsUnsupported && (byHost !== null || lensHost !== null)}
          <div class="host-figures" data-testid={lensHost !== null ? "savings-lens-host" : "savings-this-host"}>
            {#if byHost === null}
              <p class="note" data-testid="savings-host-unsupported">This optimizer version does not report savings per host.</p>
            {:else if focusRow === null}
              <p class="note" data-testid="savings-host-none">No responses counted for {focusHost} since the optimizer started.</p>
            {:else}
              <dl class="figures">
                <div class="figure">
                  <dt class="metric-label">{COLUMNS.saved} for {focusRow.host} <ScopeChip label="this host" /></dt>
                  <dd class="metric-value num">
                    {formatBytes(focusRow.saved)}
                    <span class="detail metric-context"
                      >{formatPercent(focusRow.percent, focusRow.saved)} of {formatBytes(focusRow.original)} · {formatCount(focusRow.hits)}
                      {focusRow.hits === 1 ? "response" : "responses"}</span
                    >
                  </dd>
                </div>
              </dl>
              <p class="note">{SAVINGS_QUALIFIER}</p>
            {/if}
          </div>
        {/if}
        {#if daemonView?.daemon === "ok"}
          {#if daemonView.belowFloor}
            <p class="note" data-testid="savings-below-floor">
              This optimizer version is older than {MIN_OPTIMIZER_VERSION}, the oldest this
              console supports. Update the optimizer package.
            </p>
          {/if}
          {#if daemonView.daemonStatsUnsupported}
            <p class="note" data-testid="savings-optimizer-outdated">
              This optimizer version does not provide statistics. Update the optimizer package.
            </p>
          {:else if serveView && serveView.total}
            <!-- The headline figures: side by side once the card is wide. -->
            <div class="headlines">
            <div class="headline">
            <h3 class="minor-title muted window-heading" data-testid="window-heading-optimizer">Optimizer counters (since the optimizer started)</h3>
            {#if lead?.kind === "optimization"}
              <!-- Optimization leads; compression is its own labelled figure, never added in. -->
              <dl class="figures">
                <div class="figure">
                  <dt class="metric-label">{SPLIT_TEXT.rewriteLabel}</dt>
                  <dd class="metric-value num" data-testid="savings-optimizer-total">{formatSignedBytes(lead.optimization)}</dd>
                </div>
                <div class="figure">
                  <dt class="metric-label">{SPLIT_TEXT.encodingLabel}</dt>
                  <dd class="metric-value metric-secondary num" data-testid="savings-optimizer-compression">{formatSignedBytes(lead.compression)}</dd>
                </div>
                {#if leadUnsplit !== null}
                  <!-- The rest of the combined figure, so the lines add up to it. -->
                  <div class="figure">
                    <dt class="metric-label">{SPLIT_TEXT.unsplitLabel}</dt>
                    <dd class="metric-value metric-secondary num" data-testid="savings-optimizer-unsplit">{leadUnsplit}</dd>
                  </div>
                {/if}
              </dl>
              {#if leadUnsplit !== null && lead.total.split !== null}
                <p class="note" data-testid="savings-optimizer-coverage">{SPLIT_TEXT.coverageNote(Math.floor(lead.total.split.coverage * 100))}</p>
              {/if}
              <p class="note" data-testid="savings-qualifier">{LEAD_QUALIFIER}</p>
              <p class="note" data-testid="savings-optimizer-together">
                {#if optimizerSince?.warming}Together with compression: {formatSignedBytes(serveView.total.saved)} of {formatBytes(serveView.total.original)}; {TOO_EARLY}{:else}{togetherText(serveView.total)}{/if}
              </p>
            {:else}
              <dl class="figures">
                <div class="figure">
                  <dt class="metric-label">{COLUMNS.saved}</dt>
                  <dd class="metric-value num" data-testid="savings-optimizer-total">
                    {formatSignedBytes(serveView.total.saved)}
                    <span class="detail metric-context"
                      >{#if optimizerSince?.warming}of {formatBytes(serveView.total.original)}; {TOO_EARLY}{:else}{formatPercent(serveView.total.percent, serveView.total.saved)} of {formatBytes(
                          serveView.total.original,
                        )}{/if}</span
                    >
                  </dd>
                </div>
              </dl>
              <p class="note" data-testid="savings-qualifier">{SAVINGS_QUALIFIER}</p>
              <SavingsSplitLine split={serveView.total.split} />
            {/if}
            <p class="since" data-testid="since-optimizer" title={optimizerSince?.iso ?? undefined}>
              {sinceSentence(optimizerSince, "optimizer", sampleAt ?? Date.now())}
              {#if optimizerSince?.warming}<span class="badge badge-outline-warning" data-testid="warming-pill">{TERMS.tooEarly}</span>{/if}
            </p>
            </div>
            {#if hitRate && hitRate.percent !== null}
              <div class="headline">
              <!-- Computed from module counters, so it carries the module's time base. -->
              <h3 class="minor-title muted window-heading" data-testid="window-heading-module">Module counters (since the web server started)</h3>
              <dl class="figures">
                <div class="figure">
                  <dt class="metric-label" title={servedOptimizedText(hitRate.mode).tooltip}>{TERMS.servedOptimized}</dt>
                  <dd class="metric-value num" data-testid="savings-hit-rate">
                    {#if moduleSince?.warming}<span class="too-early">{capitalize(TERMS.tooEarly)}</span>{:else}{formatPercent(hitRate.percent, hitRate.served)}{/if}
                    <span class="detail metric-context"
                      >{formatCount(hitRate.served)} of {formatCount(hitRate.total)} {servedOptimizedText(hitRate.mode).of}</span
                    >
                  </dd>
                </div>
              </dl>
              <p class="since" data-testid="since-hit-rate" title={moduleSince?.iso ?? undefined}>
                {sinceSentence(moduleSince, "web server", sampleAt ?? Date.now())}
                {#if moduleSince?.warming}<span class="badge badge-outline-warning" data-testid="warming-pill">{TERMS.tooEarly}</span>{/if}
              </p>
              </div>
            {/if}
            </div>
            {#if hitRate && hitRate.mode === "optimizable" && (hitRate.excluded ?? 0) > 0}
              <p
                class="note"
                data-testid="savings-not-optimizable"
                title="Fonts, icons and other types the optimizer does not rewrite, responses it does not record (compressed by the origin, not storable, oversized), and requests whose type was never learned"
              >
                +{formatCount(hitRate.excluded)} requests not optimizable or not recorded
              </p>
            {/if}
            {#if optimizerRegressed}
              <p class="note" data-testid="savings-optimizer-regression">
                The optimizer served more bytes than the originals on some responses; those count as negative savings above.
              </p>
            {/if}
            <!-- The optimizer's own figures again: not the module counters of the headline beside them. -->
            <h3 class="minor-title muted window-heading" data-testid="window-heading-optimizer-types">Optimizer counters by type (since the optimizer started)</h3>
            <table class="data-inline breakdown reads-across" data-testid="savings-optimizer-table" aria-label="{TERMS.countedByOptimizer}, by type">
              <thead>
                <tr><th scope="col">{COLUMNS.type}</th><th scope="col">{COLUMNS.saved}</th><th scope="col">{COLUMNS.original}</th><th scope="col">{COLUMNS.savedPercent}</th></tr>
              </thead>
              <tbody>
                {#each serveView.served as row (row.key)}
                  <tr>
                    <th scope="row">{row.label}</th>
                    <td class="num">{formatSignedBytes(row.saved)}</td>
                    <td class="num">{formatBytes(row.original)}</td>
                    <td class="num">{formatPercent(row.percent, row.saved)}</td>
                  </tr>
                {/each}
              </tbody>
            </table>
            <div class="split-types">
              {#each split as s (s.key)}
                <div class="split" data-testid="savings-split-{s.key}">
                  <h3 class="minor-title">{s.label}</h3>
                  {#if s.hasData}
                    <div
                      class="split-bar"
                      role="img"
                      aria-label="{s.label}: {s.segments
                        .map((seg) => `${seg.label} ${formatCount(seg.count)}`)
                        .join(', ')}"
                    >
                      {#each s.segments as seg (seg.key)}
                        {#if seg.count > 0}
                          <span class="bar-fill {SPLIT_PART[seg.key]}" style:flex-grow={seg.count}></span>
                        {/if}
                      {/each}
                    </div>
                    {#if s.summary}
                      <p class="split-summary num" data-testid="savings-split-summary">
                        {splitSummaryText(s.summary, s.bytesBasis)}
                      </p>
                    {/if}
                    <dl class="split-figures">
                      <div>
                        <dt><span class="split-swatch {SPLIT_PART[s.segments[0].key]}" aria-hidden="true"></span>{s.segments[0].label}</dt>
                        <dd class="num">
                          <span class="split-count">{formatCountOf(s.segments[0].count, "request", "requests")}</span>{#if s.verdict}{" · "}{formatCount(
                              s.verdict.count,
                            )}
                            {s.verdict.count === 1 ? "resource" : "resources"}, {formatBytes(s.verdict.bytes)} original{/if}
                        </dd>
                      </div>
                      <div>
                        <dt><span class="split-swatch {SPLIT_PART[s.segments[1].key]}" aria-hidden="true"></span>{s.segments[1].label}</dt>
                        <dd class="num">
                          <span class="split-count">{formatCountOf(s.segments[1].count, "request", "requests")}</span>
                        </dd>
                      </div>
                      <div>
                        <dt><span class="split-swatch {SPLIT_PART[s.segments[2].key]}" aria-hidden="true"></span>{s.segments[2].label}</dt>
                        <dd class="num">
                          <span class="split-count">{formatCountOf(s.segments[2].count, "request", "requests")}</span>{#if s.segments[2].bytes > 0}{" · "}{formatBytes(
                              s.segments[2].bytes,
                            )} sent{/if}
                        </dd>
                      </div>
                    </dl>
                  {:else}
                    <p class="note">{NO_TRAFFIC[s.key]}</p>
                  {/if}
                </div>
              {/each}
            </div>
            {#if encodingsNote}
              <p class="note" data-testid="savings-encodings-note">{encodingsNote}</p>
            {/if}
            {#if pending !== null && pending.pending > 0}
              <p class="note" data-testid="savings-pending">
                Waiting to be optimized (all types): {formatCount(pending.pending)} {pending.pending === 1 ? "request" : "requests"}
              </p>
            {/if}
            {#if pending !== null && pending.cold > 0}
              <p class="note" data-testid="savings-cold">
                Answered with the original because nothing is stored for them (typically pages and other types the optimizer does not keep):
                {formatCount(pending.cold)} {pending.cold === 1 ? "request" : "requests"}
              </p>
            {/if}
            {#if serveView.notServed.length > 0}
              <p class="note" data-testid="savings-optimizer-not-served">
                Nothing served yet for: {serveView.notServed.join(", ")}.
              </p>
            {/if}
          {:else}
            <p class="note" data-testid="savings-optimizer-none">
              The optimizer has not served anything yet.
            </p>
          {/if}
        {:else if availability}
          <p class="note" data-testid="savings-optimizer-unavailable">
            {availability.word}. {availability.detail}
          </p>
        {/if}
        <p class="more"><a href="#/optimizer?section=cache">The optimizer's cache</a></p>
      </section>

      <!-- Last in the document, so the totals come before their breakdown;
           on a wide window it lies under the module card. -->
      {#if hostTable}
        <section class="card reads-across-container" data-testid="savings-by-host-card" aria-labelledby="savings-by-host-heading">
          <h2 class="card-title" id="savings-by-host-heading">{TERMS.countedByOptimizer}, by host</h2>
          <!-- A table that may scroll sideways is a named region that takes keyboard focus (WCAG 2.1.1). -->
          <!-- svelte-ignore a11y_no_noninteractive_tabindex -->
          <div class="table-scroll" role="region" aria-label="Savings by host" tabindex="0">
            <table class="data-inline breakdown reads-across" data-testid="savings-by-host" aria-labelledby="savings-by-host-heading">
              <thead>
                <tr><th scope="col">Host</th><th scope="col">{COLUMNS.responses}</th><th scope="col">{COLUMNS.saved}</th><th scope="col">{COLUMNS.original}</th><th scope="col">{COLUMNS.savedPercent}</th></tr>
              </thead>
              <tbody>
                {#each hostTable.hosts as row (row.host)}
                  <tr>
                    <th scope="row" class="host-cell">{#each nameSegments(row.host) as part, i (i)}{part}<wbr />{/each}</th>
                    <td class="num">{formatCount(row.hits)}</td>
                    <td class="num">{formatSignedBytes(row.saved)}</td>
                    <td class="num">{formatBytes(row.original)}</td>
                    <td class="num">{formatPercent(row.percent, row.saved)}</td>
                  </tr>
                {/each}
                {#if hostTable.other}
                  <tr data-testid="savings-by-host-other">
                    <th scope="row" class="host-cell">Other hosts and responses without a host</th>
                    <td class="num">{formatCount(hostTable.other.hits)}</td>
                    <td class="num">{formatSignedBytes(hostTable.other.saved)}</td>
                    <td class="num">{formatBytes(hostTable.other.original)}</td>
                    <td class="num">{formatPercent(hostTable.other.percent, hostTable.other.saved)}</td>
                  </tr>
                {/if}
              </tbody>
            </table>
          </div>
          <p class="note">{SAVINGS_QUALIFIER}</p>
          <p class="since" data-testid="since-by-host" title={optimizerSince?.iso ?? undefined}>
            {sinceSentence(optimizerSince, "optimizer", sampleAt ?? Date.now())}
            {#if optimizerSince?.warming}<span class="badge badge-outline-warning" data-testid="warming-pill">{TERMS.tooEarly}</span>{/if}
          </p>
        </section>
      {/if}
    </div>

    <section class="card chart-card" data-testid="savings-chart-card" aria-labelledby="savings-chart-heading">
      <h2 class="card-title" id="savings-chart-heading" data-testid="savings-chart-window">
        Savings: {chartView ? chartWindowLabel(chartView.timestamps) : "collecting samples"}
      </h2>
      {#if chartView}
        <div class="chart-legend" data-testid="savings-chart-legend">
          {#each chartView.series as s, i (s.label)}
            <span class="chart-legend-item">
              <!-- The series' key: its colour and dash pattern, as the chart draws it. -->
              <svg class="chart-swatch" width="20" height="8" aria-hidden="true">
                <line x1="0" y1="4" x2="20" y2="4" style:stroke="var({seriesToken(i)})" stroke-width="2" stroke-dasharray={dashArray(i, chartView.series.length)} />
              </svg>
              {s.label}
              <span class="legend-value num">{latestSeriesValue(s.data)}</span>
            </span>
          {/each}
        </div>
        <TimeSeriesChart
          title="Savings rate (bytes per second)"
          timestamps={chartView.timestamps}
          series={chartView.series}
          height={220}
          showLegend={false}
          tickValues={bytesRateTicks}
          formatValue={formatSignedBytesRate}
        />
      {:else}
        <p class="note" data-testid="savings-chart-warming">
          The chart fills in as samples arrive, one per refresh.
        </p>
      {/if}
      {#if logFailed}
        <p class="note" data-testid="savings-chart-history-failed">The logged history could not be read, so the chart starts now.</p>
      {/if}
    </section>
  {/if}
</div>

<style>
  /* Compression, shown beside the optimization figure: same scale, one step down. */
  .metric-secondary {
    font-size: var(--ps-font-size-xl);
  }
  .cards {
    display: grid;
    gap: var(--ps-space-md);
    /* A card keeps its own height, not its tallest neighbour's. */
    align-items: start;
  }
  /* With a per-host table: two equal columns once two cards fit side by
     side, never three. The optimizer card takes the second column over
     both rows; the first row is as tall as the module card, so the
     per-host card lies directly under it. */
  /* Two columns only on a wide window: below it the per-host table gets
     the full width, so its host names and five columns are not squeezed
     into half a laptop or tablet screen. */
  @media (min-width: 75rem) {
    .cards.paired {
      grid-template-columns: repeat(
        auto-fit,
        minmax(min(100%, max(var(--ps-card-min), calc(50% - var(--ps-space-md)))), 1fr)
      );
      grid-template-rows: auto 1fr;
    }
    .cards.paired > .optimizer-card {
      grid-row: span 2;
    }
  }
  .chart-card {
    margin-top: var(--ps-space-md);
    overflow: hidden;
  }
  .delivered-card {
    margin-bottom: var(--ps-space-md);
  }
  /* The two families side by side once the card is wide enough for two tables. */
  .families {
    display: grid;
    grid-template-columns: repeat(auto-fit, minmax(min(100%, 26rem), 1fr));
    gap: var(--ps-space-md) var(--ps-space-lg);
    align-items: start;
    margin-top: var(--ps-space-sm);
  }
  .history {
    margin-top: var(--ps-space-sm);
  }
  /* One cell for the reserved copy and the history that replaces it; the cell is as tall as the taller. */
  .history-slot {
    display: grid;
  }
  .history-slot > * {
    grid-area: 1 / 1;
    min-width: 0;
  }
  .history-reserve {
    visibility: hidden;
  }
  .history-reserve > p::before {
    content: attr(data-text);
  }
  /* A grid item may shrink below its table, so the table's region scrolls instead of the page. */
  .family {
    min-width: 0;
  }
  .chart-legend {
    display: flex;
    flex-wrap: wrap;
    gap: var(--ps-space-sm) var(--ps-space-lg);
    margin-bottom: var(--ps-space-xs);
    font-size: var(--ps-font-size-xs);
    color: var(--ps-text-secondary);
  }
  .chart-legend-item {
    display: inline-flex;
    align-items: center;
    gap: var(--ps-space-xs);
  }
  .chart-swatch {
    flex: none;
  }
  /* Each series' latest rate, as a figure beside its name. */
  .legend-value {
    font-size: var(--ps-type-card-title-size);
    font-weight: 600;
    color: var(--ps-text);
  }
  /* Headline figures sit side by side once their card is wide enough. */
  .headlines {
    display: grid;
    grid-template-columns: repeat(auto-fit, minmax(min(100%, var(--ps-figure-min)), 1fr));
    column-gap: var(--ps-space-lg);
  }
  .figures {
    display: grid;
    gap: var(--ps-space-sm);
    margin: var(--ps-space-sm) 0;
  }
  .figure dd {
    margin: 0;
    overflow-wrap: anywhere;
  }
  .detail {
    display: block;
    font-weight: 400;
  }
  /* Words where a figure would be: read as a sentence, not as a headline. */
  .too-early {
    font-size: var(--ps-type-body-size);
    font-weight: 400;
  }
  .scope-line {
    margin-bottom: var(--ps-space-md);
  }
  /* Only host names break. */
  .breakdown .host-cell {
    white-space: normal;
  }
  /* In a very narrow window (a small phone, a desktop window at 400% zoom)
     four columns of figures are wider than their card at the usual size:
     the tables step down a size, set their headings lighter and close their
     columns up, so they stay tables and stay inside the card, also in a
     wide system font. */
  @media (max-width: 360px) {
    .breakdown {
      font-size: var(--ps-font-size-xs);
    }
    .breakdown thead th {
      font-weight: 500;
    }
    .breakdown th, .breakdown td {
      padding-right: var(--ps-space-xs);
    }
    .breakdown th:last-child, .breakdown td:last-child {
      padding-right: 0;
    }
  }
  .onboarding-title { font-weight: 600; }
  .since {
    margin: var(--ps-space-xs) 0 0;
    font-size: var(--ps-font-size-xs);
    color: var(--ps-text-secondary);
  }
  .split-types {
    display: grid;
    gap: var(--ps-space-md);
    margin-top: var(--ps-space-md);
  }
  /* In a card as wide as the page the types sit side by side. */
  .cards:not(.paired) .split-types {
    grid-template-columns: repeat(auto-fit, minmax(min(100%, var(--ps-figure-min)), 1fr));
    column-gap: var(--ps-space-lg);
  }
  /* A stacked bar: one .bar-fill per share, sized by its count. The track
     shows only in the gaps, so two shares read apart whatever their fills:
     also where the user's palette paints every fill in one colour. */
  .split-bar {
    display: flex;
    gap: 2px;
    height: 12px;
    border-radius: var(--ps-border-radius);
    overflow: hidden;
    background: var(--ps-surface);
    margin: 0 0 var(--ps-space-xs);
  }
  .split-swatch {
    display: inline-block;
    width: 0.75em;
    height: 0.75em;
    margin-right: var(--ps-space-xs);
    border-radius: 2px;
    vertical-align: baseline;
  }
  /* The legend: the three shares on one line where the card is wide enough,
     each with its swatch, its name and its count. */
  .split {
    container-type: inline-size;
  }
  .split-figures {
    margin: 0;
    display: flex;
    flex-wrap: wrap;
    gap: 0 var(--ps-space-md);
    font-size: var(--ps-font-size-xs);
  }
  .split-figures > div {
    display: flex;
    flex-wrap: wrap;
    align-items: baseline;
    gap: 0 var(--ps-space-xs);
    min-width: 0;
  }
  .split-figures dt {
    font-weight: 500;
    color: var(--ps-text-secondary);
    white-space: nowrap;
  }
  .split-figures dd {
    margin: 0;
    color: var(--ps-text);
  }
  .split-count {
    white-space: nowrap;
  }
  /* A wide card keeps the three on one line also in a wide system font: a
     long count wraps beside its name rather than push a share down. */
  @container (min-width: 46rem) {
    .split-figures,
    .split-figures > div {
      flex-wrap: nowrap;
    }
    .split-figures > div {
      min-width: auto;
    }
  }
  .split-summary {
    margin: 0 0 var(--ps-space-xs);
    font-size: var(--ps-font-size-sm);
    color: var(--ps-text);
  }

  .host-figures {
    margin-bottom: var(--ps-space-md);
    padding-bottom: var(--ps-space-sm);
    border-bottom: 1px solid var(--ps-border-light);
  }

  .table-scroll {
    overflow-x: auto;
  }

  /* A host name breaks between its labels (<wbr> after each dot and
     hyphen), never in the middle of one. */
  .host-cell {
    overflow-wrap: break-word;
    min-width: 8rem;
  }
  /* Where the table reads across, a host name keeps one line. */
  @container (min-width: 36rem) {
    .breakdown .host-cell {
      white-space: nowrap;
    }
    /* Chromium still breaks at a <wbr> under nowrap: take them out here. */
    .breakdown .host-cell :global(wbr) {
      display: none;
    }
  }

  .reasons {
    margin: 0;
    padding: 0;
    list-style: none;
  }
  .reasons li {
    margin-bottom: var(--ps-space-xs);
  }
  .reason {
    display: flex;
    justify-content: space-between;
    gap: var(--ps-space-sm);
  }
</style>

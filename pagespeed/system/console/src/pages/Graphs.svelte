<!--
  SPDX-License-Identifier: Apache-2.0
  Copyright (c) 2024-2026 We-Amp B.V.
-->

<script module lang="ts">
  /** The statistics log is reread at most this often: it gains one sample
      per logging interval, so faster rereads buy nothing. */
  export const LOG_REFETCH_MS = 60_000;
  /** Matching counters are revealed in pages of this many cards. */
  export const PAGE_SIZE = 48;
</script>

<script lang="ts">
  // Graphs: every numeric counter as a time series. Every range first
  // draws the module's statistics log for that range (reread at most once
  // a minute) and merges the live ring buffer this page's statistics poll
  // feeds into the same series: short ranges gain a dense live tail, wide
  // ranges get their last hour densified. Counters are graphed as rates per
  // second once the module names its gauges (or the viewer asks); gauges
  // are always raw, and a counter reset (a restart or a configuration reload) is a gap, not a spike.
  import { usePolling } from "$lib/api/polling.svelte";
  import { isBusyAnswer } from "$lib/api/poller";
  import type { TimeRangeParams } from "$lib/api/types";
  import PageHeader from "$lib/PageHeader.svelte";
  import RefreshNotice from "$lib/RefreshNotice.svelte";
  import ScopeChip from "$lib/ScopeChip.svelte";
  import LoadError from "$lib/LoadError.svelte";
  import { describeLoadError } from "$lib/utils/load-error";
  import TimeSeriesChart from "$lib/TimeSeriesChart.svelte";
  import { averageBytesRateText, averageRateText, bytesRateTicks } from "$lib/utils/chart-summary";
  import { formatClock, formatCount, formatIsoTitle, formatPercent, formatSpan, localZoneText } from "$lib/utils/format";
  import {
    formatRate,
    graphTitle,
    lastSampleForDisplay,
    latestForDisplay,
    latestIndex,
    loadDeltaView,
    saveDeltaView,
    seriesForDisplay,
    type Sample,
  } from "$lib/utils/graph-series";
  import {
    ALL_RECORDED,
    defaultRangeMinutes,
    heldSpanText,
    historyCadenceText,
    nextLogOldest,
    RANGE_MINUTES,
    rangeMinutesOf,
    restartTimes,
  } from "$lib/utils/graph-range";
  import { mergeSeries, sliceSince } from "$lib/utils/merge-series";
  import {
    graphsView,
    historyFirst,
    historyNoteText,
    isGraphsAbsent,
    LIVE_ONLY_SUFFIX,
    perVhostConsoleHref,
    type GraphsView,
  } from "$lib/utils/graphs-view";
  import { LIVE_POLL_SECONDS, liveSeries, pushSample, SAVINGS_GROUP } from "$lib/utils/live-series";
  import type { DaemonStatsResponse } from "$lib/api/types";
  import { activeLensHost } from "$lib/host-lens.svelte";
  import { TERMS } from "$lib/data/terms";
  import { router } from "$lib/router.svelte";
  import { replaceViewParams } from "$lib/utils/view-address";
  import {
    CURATED_GROUP,
    CURATED_LOG_VARIABLES,
    CURATED_SERIES,
    countersHref,
    restartIntervals,
    curatedCharts,
    curatedFocus,
    curatedFromLog,
    curatedSample,
    keepFocus,
    mergeCurated,
    MIN_SHARE_BASE,
    parseCountersParam,
    type CuratedChart,
    type CuratedUnit,
  } from "$lib/utils/graphs-curated";
  import { consoleHostName, hostSavingsView, siteRow } from "$lib/utils/host-savings";
  import { variablesOf } from "$lib/utils/overview";
  import { serverWideNames } from "$lib/utils/stat-table";
  import { useConsole } from "$lib/api/context";

  const { api, scope, lens } = useConsole();
  // A chart's plot keeps sensible proportions on a wide window: it grows
  // with its width (width over height) from 160 px up to this height.
  const CHART_ASPECT = 3.5;
  const CHART_MAX_HEIGHT = 320;

  // The default charts' live group (idempotent across mounts).
  liveSeries.register(CURATED_GROUP, CURATED_SERIES);

  // counters=all: every counter, as before; counters=a,b: the default
  // charts plus those counters; no parameter: the default charts.
  const counters = parseCountersParam(router.params.get("counters"));
  const showAll = counters.all;
  let pinned = $state<string[]>(counters.pinned);
  let lensHost = $derived(activeLensHost(scope, lens));
  /** A per-vhost console's site once the optimizer reports savings per host (set by the poll). */
  let siteHost = $state<string | null>(null);
  // Whose optimizer savings: the lens host, or the site a per-vhost console
  // is given (the module's marker, or its own name from an older module);
  // otherwise the whole server.
  let focusHost = $derived(lensHost ?? siteHost);

  const timeRangeOptions = [
    { label: "Last 5 minutes", value: "5" },
    { label: "Last 15 minutes", value: "15" },
    { label: "Last 30 minutes", value: "30" },
    { label: "Last 1 hour", value: "60" },
    { label: "Last 6 hours", value: "360" },
    { label: "Last 24 hours", value: "1440" },
    { label: "Last 7 days", value: "10080" },
    { label: "All recorded", value: ALL_RECORDED },
  ];
  const RANGE_VALUES: readonly string[] = timeRangeOptions.map((o) => o.value);

  // range= in the address: a reload or a shared link opens the same range.
  // A value this page does not offer is dropped from the address.
  const linkedRange = router.params.get("range");
  const linkedRangeKnown = linkedRange !== null && RANGE_VALUES.includes(linkedRange);
  let timeRange = $state(linkedRangeKnown ? (linkedRange as string) : "15");
  if (linkedRange !== null && !linkedRangeKnown) replaceViewParams({ range: null });
  /**
   * False until the viewer picks a range: until then the first read asks for
   * the widest range and the page starts on the narrowest one that holds the
   * whole logged history.
   */
  let rangeChosen = linkedRangeKnown;
  /** True once the default range has been set from the log (or there was none to set it from). */
  let rangeDefaulted = false;
  /** null: the viewer never chose — the default follows the reply's gauges field. */
  let deltaChoice = $state<boolean | null>(loadDeltaView());
  let search = $state("");
  let shownCount = $state(PAGE_SIZE);
  /** The module's gauge names; null while (and when) the reply omits the list. */
  let gaugeNames = $state<string[] | null>(null);
  /** The counters whose values are the whole server's although this is a host's console. */
  let serverWide = $state<ReadonlySet<string>>(new Set());
  let logView = $state<GraphsView | null>(null);
  /** The last history read failed (not "absent"): the charts draw only the live samples. */
  let logFailure = $state.raw<unknown>(null);
  let logFailureRaw = $derived(logFailure === null ? null : describeLoadError(logFailure, "").raw);

  // Fetch bookkeeping, deliberately not reactive: the read budget must not
  // depend on renders.
  let logFetchedAt = 0;
  let logRequested = true;

  let updatedAt = $state<number | null>(null);
  let cadenceText = $derived(historyCadenceText(logView));
  /** The log's oldest sample as far as the reads so far show (the first read is of the widest range). */
  let logOldest = $state<number | null>(null);
  let heldText = $derived(updatedAt === null ? null : heldSpanText(logView, rangeMinutesOf(timeRange), updatedAt, logOldest));
  /** When the web server process that answered the statistics read started (epoch seconds); null when unknown. */
  let processStartSec = $state<number | null>(null);



  function buildParams(minutes = rangeMinutesOf(timeRange)): TimeRangeParams {
    const now = Date.now();
    // "All recorded" asks from the start of time: the log answers what it holds.
    return { start: Number.isFinite(minutes) ? now - minutes * 60 * 1000 : 0, end: now };
  }

  /** The delta view: the viewer's choice, or on exactly when the module names its gauges. */
  let deltaView = $derived(deltaChoice ?? (gaugeNames !== null));
  let gauges = $derived(new Set(gaugeNames ?? []));

  // One poll, two sources: every sample feeds the live ring buffer from
  // stats_json; the statistics log is (re)read when the range changes, on
  // an explicit Refresh, and otherwise at most once a minute. A range
  // change invalidates the poller: an answer for the old range still in
  // flight is dropped, and the new range is read as soon as that pending
  // read settles.
  const graphs = usePolling<number>(async () => {
    // The optimizer's figures ride along for the default charts; an
    // optimizer that does not answer leaves its two charts without data.
    const daemonRead: Promise<DaemonStatsResponse | null> = api.daemonStats().catch(() => null);
    const stats = await api.getStats();
    const daemon = await daemonRead;
    const at = Date.now() / 1000;
    const byHost = hostSavingsView(daemon?.serve_savings_by_host);
    if (byHost !== null) lens.observe(byHost.hosts.map((r) => r.host));
    // A per-vhost console's site: the module's marker, or its own name.
    siteHost = !scope.isGlobal && byHost !== null ? siteRow(byHost, consoleHostName(scope.host)).host : null;
    // The sample is recorded with the host it was read for, so a later
    // change of host never draws it under the new one.
    const sampleHost = activeLensHost(scope, lens) ?? siteHost;
    pushSample(liveSeries, CURATED_GROUP, at, curatedSample(variablesOf(stats), daemon, sampleHost), LIVE_POLL_SECONDS);
    const started = variablesOf(stats).process_start_ms;
    processStartSec = started !== undefined && started > 0 ? started / 1000 : null;
    curatedFocus.record(at, sampleHost);
    for (const [name, value] of Object.entries(variablesOf(stats))) {
      liveSeries.register(name, ["value"]);
      liveSeries.push(name, at, [value]);
    }
    serverWide = serverWideNames(stats, scope.isGlobal);
    gaugeNames = Array.isArray(stats.gauges)
      ? stats.gauges.filter((x): x is string => typeof x === "string")
      : null;
    if (logRequested || Date.now() - logFetchedAt >= LOG_REFETCH_MS) {
      // Record the attempt before the fetch: a missing endpoint must not
      // be retried on every statistics poll.
      logRequested = false;
      logFetchedAt = Date.now();
      // The default charts read their counters by name: the log's default
      // reply is a fixed set that leaves some of them out. Every counter
      // (counters=all) is that default set.
      const names = showAll ? undefined : [...CURATED_LOG_VARIABLES, ...pinned];
      // Until a range is set, read the widest one: the page starts on the
      // narrowest range that holds all of it.
      const probing = !rangeChosen && !rangeDefaulted;
      try {
        const params = buildParams(probing ? RANGE_MINUTES[RANGE_MINUTES.length - 1] : undefined);
        logView = graphsView(await api.getGraphs(params, names));
        logFailure = null;
        const widest = (params.end ?? 0) - (params.start ?? 0) >= RANGE_MINUTES[RANGE_MINUTES.length - 1] * 60_000;
        logOldest = nextLogOldest(logOldest, logView, params.start ?? 0, widest);
        if (probing) {
          rangeDefaulted = true;
          const minutes = defaultRangeMinutes(logView, Date.now());
          if (minutes !== null && !rangeChosen) timeRange = String(minutes);
        }
      } catch (e) {
        if (e instanceof Error && isGraphsAbsent(e)) {
          logView = { kind: "absent", detail: "" };
          logFailure = null;
        } else if (e instanceof Error && isBusyAnswer(e)) {
          // Another reader holds the history read: no answer this round,
          // not a failure. What is drawn stays drawn and the normal cadence
          // asks again; with nothing drawn yet, the next poll asks.
          if (logView?.kind !== "data") logRequested = true;
        } else if (logView?.kind !== "data") {
          // The live sample above stands: the charts draw what this page
          // sampled, under one notice. The history is asked again on the
          // next Refresh or at the normal cadence, not on every poll.
          logView = null;
          logFailure = e;
        }
        // A later read that fails keeps the history already drawn.
      }
    }
    updatedAt = Date.now();
    return at;
  }, LIVE_POLL_SECONDS * 1000);

  const vhostHref = perVhostConsoleHref(api.basePath);

  function changeRange(value: string) {
    rangeChosen = true;
    timeRange = value;
    replaceViewParams({ range: value });
    logRequested = true;
    graphs.invalidate();
  }

  function toggleDeltaView() {
    deltaChoice = !deltaView;
    saveDeltaView(deltaChoice);
  }

  function toggleAutoRefresh() {
    if (graphs.autoRefresh) {
      graphs.stop();
    } else {
      graphs.start();
    }
  }

  interface ChartCard {
    name: string;
    title: string;
    /** Epoch seconds: log history and live tail merged and sorted. */
    timestamps: number[];
    series: Sample[];
    liveSince: number | null;
    liveOnly: boolean;
    /** True when the card draws rates per second (formats values with the unit). */
    isRate: boolean;
    /** Web server restarts inside the card's span (epoch seconds). */
    markers: number[];
    /** Samples in the range (values read, not values plotted). */
    samples: number;
  }

  interface GraphsPage {
    /**
     * Filtered names with at least one point in the selected range: those
     * with logged history first, each group sorted by name.
     */
    names: string[];
    /** The one note on how many of `names` have logged history; null when all do or the history was not read. */
    historyNote: string | null;
    /** The merged cards for the rendered page of `names`. */
    charts: ChartCard[];
  }

  // The charts to draw. Re-derives after every completed sample by
  // referencing graphs.data (the live store itself is not reactive), and
  // whenever the log view, the range, the filter, the toggle or the gauges
  // list changes. Only samples inside the selected range count: the window
  // moves with each completed sample, and a log reply fetched up to a minute
  // ago can carry points that have since left it. The names are listed
  // cheaply first; only the rendered page of cards is merged and shaped.
  let view = $derived.by<GraphsPage | null>(() => {
    const sampled = graphs.data;
    if (sampled === undefined || sampled === null) return null;
    const sinceSec = sampled - rangeMinutesOf(timeRange) * 60;
    const q = search.toLowerCase();
    const lv: GraphsView | null = logView;
    // The log's values keyed by name, timestamps converted to seconds. Every
    // logged series shares the one timestamp array, so the window check
    // looks at its newest entry only.
    const logged = new Map<string, Sample[]>();
    let logTimestampsSec: number[] = [];
    if (lv !== null && lv.kind === "data") {
      logTimestampsSec = lv.timestamps.map((t) => t / 1000);
      for (const g of lv.graphs) logged.set(g.name, g.data);
    }
    /** True when the named logged series has a sample inside the window. */
    function logInWindow(name: string): boolean {
      const data = logged.get(name);
      if (data === undefined) return false;
      const n = Math.min(logTimestampsSec.length, data.length);
      return n > 0 && logTimestampsSec[n - 1] >= sinceSec;
    }
    const names = new Set<string>([...liveSeries.names(), ...logged.keys()]);
    names.delete(SAVINGS_GROUP);
    names.delete(CURATED_GROUP);
    const wanted = showAll ? null : new Set(pinned);
    const listed: string[] = [];
    for (const name of [...names].sort()) {
      if (wanted !== null && !wanted.has(name)) continue;
      if (showAll && q && !name.toLowerCase().includes(q)) continue;
      const liveNewest = liveSeries.newestTimestamp(name);
      if ((liveNewest !== null && liveNewest >= sinceSec) || logInWindow(name)) listed.push(name);
    }
    // The module logs history for a fixed list of counters: those come
    // first, and one note says how many, instead of a sentence on each of
    // the others. Only a history read that answered counts them.
    const ordered = historyFirst(listed, logInWindow);
    const historyNote = lv !== null && lv.kind === "data" ? historyNoteText(ordered.logged, listed.length) : null;
    const charts: ChartCard[] = [];
    for (const name of ordered.names.slice(0, shownCount)) {
      const log = sliceSince(logTimestampsSec, logged.get(name) ?? [], sinceSec);
      const liveView = liveSeries.get(name);
      const live =
        liveView === null
          ? { timestamps: [], values: [] }
          : sliceSince(liveView.timestamps, liveView.series[0], sinceSec);
      const merged = mergeSeries(log.timestamps, log.values, live.timestamps, live.values);
      if (merged.timestamps.length === 0) continue;
      const gauge = gauges.has(name);
      // A gauge goes down by itself: only the current start marks a restart on it.
      const markers = restartTimes(merged.timestamps, gauge ? [] : [merged.values], processStartSec);
      const isRate = deltaView && !gauge;
      // A rate breaks at a restart: the interval that holds one is no value.
      const breaks = isRate ? restartIntervals(merged.timestamps, markers) : new Set<number>();
      charts.push({
        name,
        title: graphTitle(name, deltaView, gauge),
        timestamps: merged.timestamps,
        series: seriesForDisplay(merged.timestamps, merged.values, deltaView, gauge).map((v, i) => (breaks.has(i) ? null : v)),
        liveSince: merged.liveSince,
        // Live-only whenever the log contributed no points to this series;
        // when the log is absent, unwritten or range-empty the page-level
        // notice above the grid says why.
        liveOnly: merged.liveOnly,
        isRate,
        markers,
        samples: merged.values.filter((v) => v !== null && Number.isFinite(v)).length,
      });
    }
    return { names: ordered.names, historyNote, charts };
  });

  // The key graphs over the selected range: the statistics log's module
  // history merged with the live tail. The optimizer savings graph plots
  // only the samples read for the current focus host: after a change of
  // host it shows a gap and starts again. A graph with neither a value nor
  // two samples is listed in one empty state instead of drawn empty; a graph
  // counted in the whole server's statistics only is left out of a per-host
  // console, where it would wait for ever.
  let curated = $derived.by(() => {
    const sampled = graphs.data;
    if (showAll || sampled === undefined || sampled === null) return null;
    const sinceSec = sampled - rangeMinutesOf(timeRange) * 60;
    const merged = mergeCurated(curatedFromLog(logView), liveSeries.get(CURATED_GROUP), sinceSec);
    const charts = curatedCharts(merged.timestamps, keepFocus(merged.timestamps, merged.raw, curatedFocus, focusHost), processStartSec)
      .filter((c) => scope.isGlobal || c.globalOnly !== true);
    // A key graph gets a card once it has a value, or enough samples to say
    // it had none; until then it is named in one line of what is waiting. A
    // single sample has no time axis to draw on, so it waits for a second.
    const shown = (c: CuratedChart) => c.timestamps.length >= 2 && (c.hasData || c.samples >= MIN_SAMPLES);
    return { shown: charts.filter(shown), hidden: charts.filter((c) => !shown(c)) };
  });

  // "Add a counter": up to twelve counters matching the field, not shown yet.
  let addMatches = $derived.by(() => {
    const sampled = graphs.data;
    const q = search.trim().toLowerCase();
    if (showAll || q === "" || sampled === undefined || sampled === null) return [];
    const all = new Set<string>([...liveSeries.names(), ...(logView?.kind === "data" ? logView.graphs.map((g) => g.name) : [])]);
    all.delete(SAVINGS_GROUP);
    all.delete(CURATED_GROUP);
    return [...all].filter((n) => n.toLowerCase().includes(q) && !pinned.includes(n)).sort().slice(0, 12);
  });

  function setPinned(next: string[]): void {
    pinned = next;
    // A newly pinned counter's history is read by name.
    logRequested = true;
    history.replaceState(history.state, "", countersHref(next, window.location.hash));
  }

  function curatedTitle(chart: CuratedChart): string {
    // The host the optimizer savings follow: the lens, or a per-vhost console's own.
    return chart.id === "optimizer_saved" && focusHost !== null ? `${chart.title} for ${focusHost}` : chart.title;
  }

  /** The value axis's unit for a key graph, printed once; bytes take theirs from the ticks. */
  function curatedAxisUnit(unit: CuratedUnit): string {
    return unit === "per-second" ? "per second" : unit === "percent" ? "%" : "";
  }

  /** Fewer samples in the range than this draw a sentence, not a plot. */
  const MIN_SAMPLES = 3;

  function curatedFormat(unit: CuratedUnit): (v: number) => string {
    switch (unit) {
      case "bytes-per-second":
        // Signed: an optimized response can be larger than its original.
        return averageBytesRateText;
      case "percent":
        return (v) => formatPercent(v);
      case "per-second":
        return averageRateText;
      default:
        return (v) => formatCount(v);
    }
  }

  let rendered = $derived(view?.charts ?? []);
  let remaining = $derived(Math.max(0, (view?.names.length ?? 0) - shownCount));

  /** The plottable values of a series, with gaps dropped. */
  function plotted(series: Sample[]): number[] {
    return series.filter((v): v is number => v !== null && Number.isFinite(v));
  }

  /** When the "Latest" figure was sampled, for its tooltip. */
  function latestTitle(timestamps: number[], series: Sample[]): string | undefined {
    const i = latestIndex(series);
    return i < 0 ? undefined : formatIsoTitle(timestamps[i] * 1000);
  }

  function formatSample(v: number | null, isRate: boolean): string {
    if (v === null) return "—";
    return isRate ? formatRate(v) : formatCount(v);
  }
</script>
<div class="page">
  <PageHeader
    title="Graphs"
    updatedAt={updatedAt}
    refresh={{
      autoRefresh: graphs.autoRefresh,
      intervalMs: 5000,
      onToggle: toggleAutoRefresh,
      onRefresh: () => {
        logRequested = true;
        return graphs.refresh();
      },
    }}
  >
    {#snippet toolbar()}
      <label class="control-label field-label">
        Time range
        <select class="control field" value={timeRange} onchange={(e) => changeRange(e.currentTarget.value)}>
          {#each timeRangeOptions as opt (opt.value)}
            <option value={opt.value}>{opt.label}</option>
          {/each}
        </select>
      </label>
      <label class="control-label field-check">
        <input type="checkbox" checked={deltaView} onchange={toggleDeltaView} />
        Show as rate per second
      </label>
      <input
        class="control field field-search"
        type="search"
        aria-label={showAll ? "Filter graphs" : "Add a counter"}
        placeholder={showAll ? "Filter graphs" : "Add a counter"}
        bind:value={search}
        oninput={() => (shownCount = PAGE_SIZE)}
      />
    {/snippet}
  </PageHeader>

  {#if graphs.data !== null}
    <RefreshNotice error={graphs.error} {updatedAt} nextAt={graphs.nextAt} />
  {/if}
  {#if cadenceText}
    <p class="note" data-testid="graphs-cadence">{cadenceText}</p>
  {/if}
  {#if heldText}
    <p class="note" data-testid="graphs-held-span">{heldText}</p>
  {/if}

  {#if logFailure !== null}
    <div class="notice notice-warning graphs-history-failed" role="status" data-testid="graphs-history-failed">
      <p>The logged history could not be read. The graphs below show only what this page has sampled.</p>
      {#if logFailureRaw !== null}
        <details class="graphs-history-details">
          <summary>Technical details</summary>
          <p><code>{logFailureRaw}</code></p>
        </details>
      {/if}
    </div>
  {:else if logView !== null && logView.kind === "absent"}
    <p class="note" data-testid="graphs-absent">
      This build does not serve graphs data{logView.detail === "" ? "." : `: ${logView.detail}.`}
    </p>
  {:else if logView !== null && logView.kind === "no-log"}
    <p class="note" data-testid="graphs-no-log">
      No logged history. The graphs below start now and grow while this page is open. Turn on
      StatisticsLogging to keep history.
    </p>
    {#if scope.isGlobal && vhostHref !== null}
      <p class="note" data-testid="graphs-global-idle">
        These graphs cover the whole server. Each host has its own:
        <a href={vhostHref}>per-host graphs</a>.
      </p>
    {/if}
  {:else if logView !== null && logView.kind === "empty-range"}
    <div data-testid="graphs-empty-range">
      <p class="note">No logged samples in this time range; the graphs below draw the live poll.</p>
      {#if scope.isGlobal && vhostHref !== null}
        <p class="note" data-testid="graphs-global-idle">
          These graphs cover the whole server. Each host has its own:
          <a href={vhostHref}>per-host graphs</a>.
        </p>
      {/if}
    </div>
  {/if}

  {#if !showAll}
    {#if lensHost !== null}
      <p class="note" data-testid="curated-lens-note">
        {TERMS.hostFilter} {lensHost}: the optimizer savings graph shows this host; the module's graphs cover the whole server.
      </p>
    {/if}
    {#if !scope.isGlobal && focusHost === null && curated !== null && curated.shown.some((c) => c.id === "optimizer_saved")}
      <p class="note" data-testid="curated-whole-server-note">The optimizer savings graph covers the whole server.</p>
    {/if}
    {#if addMatches.length > 0}
      <ul class="add-list control-group" data-testid="graphs-add" aria-label="Counters to add">
        {#each addMatches as name (name)}
          <li><button type="button" class="control btn btn-secondary btn-compact" aria-label="Add {name}" onclick={() => { setPinned([...pinned, name]); search = ""; }}>+ {name}</button></li>
        {/each}
      </ul>
    {/if}
    {#if curated !== null}
      <section class="curated" aria-labelledby="curated-heading">
        <h2 id="curated-heading" class="section-title">Key graphs</h2>
        <p class="note graphs-legend" data-testid="graphs-legend">
          <span class="legend-key legend-average" aria-hidden="true"></span> Dashed line: average over the range.
          <span class="legend-key legend-restart" aria-hidden="true"></span> Dotted line: web server restart or configuration reload: counters start again, the line breaks.
          A share's point covers at least {MIN_SHARE_BASE} requests or lookups, joining earlier intervals within the hour when one counted fewer.
          Times are in your time zone ({localZoneText(Date.now())}).
        </p>
        {#if curated.shown.length > 0}
          <div class="charts">
            {#each curated.shown as chart (chart.id)}
              {@const title = curatedTitle(chart)}
              {@const format = curatedFormat(chart.unit)}
              {@const newest = chart.unit === "percent" ? lastSampleForDisplay(chart.series) : latestForDisplay(chart.series)}
              <!-- A share over a handful of requests swings between 0 and 100%: not shown. The newest
                   point may be a joined one, or a gap when even the hour holds too few: the count is said either way. -->
              {@const few = chart.unit === "percent" && chart.latestBase !== null && chart.latestBase > 0 && chart.latestBase < MIN_SHARE_BASE}
              {@const latest = few ? null : newest}
              <!-- A share is per interval: its figure is the newest interval's, and
                   an interval without requests says so instead of a bare dash. -->
              {@const share = chart.unit === "percent"}
              <!-- The cache shares count lookups; Served optimized counts requests. -->
              {@const idle = chart.id === "hit_rate" ? "requests" : "lookups"}
              <!-- The dot is the figure in the head: a share whose newest interval has none draws no dot. -->
              <section class="card chart-card" data-testid="curated-{chart.id}">
                <div class="chart-head">
                  <h3 class="card-title chart-title" {title}>{title}</h3>
                  {#if chart.average !== null}
                    <!-- The range's figure leads; the newest interval follows with its span. -->
                    <p class="chart-figure">
                      <span class="metric-label"><span class="legend-key legend-average" aria-hidden="true"></span> Average over the range</span>
                      <span class="chart-figure-value" data-testid="curated-average">{format(chart.average)}</span>
                    </p>
                  {:else}
                    <p class="chart-figure">
                      <span class="metric-label">Latest</span>
                      <span class="chart-figure-value" class:chart-figure-none={share && latest === null && chart.noRequests} data-testid="curated-latest" title={latest === null ? undefined : latestTitle(chart.timestamps, chart.series)}>{latest !== null ? format(latest) : share && chart.noRequests ? `No ${idle}` : "—"}</span>
                    </p>
                  {/if}
                </div>
                {#if chart.average !== null}
                  <p class="note chart-latest" data-testid="curated-latest-line">
                    Latest{chart.latestSpanS !== null ? ` ${formatSpan(chart.latestSpanS)}` : ""}:
                    <span class="num" data-testid="curated-latest" title={latest === null ? undefined : latestTitle(chart.timestamps, chart.series)}
                      >{latest !== null
                        ? format(latest)
                        : few
                          ? `${formatCount(chart.latestBase ?? 0)} ${idle}, too few for a share`
                          : share && chart.noRequests
                            ? `no ${idle}`
                            : "—"}</span
                    >
                  </p>
                {/if}
                {#if !chart.hasData}
                  <!-- Enough samples, no value: a share whose counters did not move in the range. -->
                  <p class="note chart-collecting" data-testid="graph-quiet">{share ? (chart.thinIntervals > 0 ? `Too few ${idle} in this range for a share: a point needs at least ${MIN_SHARE_BASE} within an hour.` : `No ${idle} in this range.`) : "No values in this range."}</p>
                {:else}
                  <TimeSeriesChart
                    {title}
                    timestamps={chart.timestamps}
                    series={[{ label: title, data: chart.series }]}
                    height={160}
                    aspect={CHART_ASPECT}
                    maxHeight={CHART_MAX_HEIGHT}
                    showLegend={false}
                    formatValue={format}
                    unit={curatedAxisUnit(chart.unit)}
                    scale={share ? "percent" : "zero"}
                    markers={chart.markers}
                    reference={chart.average === null ? null : { value: chart.average, label: `average ${format(chart.average)}`, inHead: true }}
                    latestDot={!share || latest !== null}
                    latestText={share ? (latest !== null ? format(latest) : few ? `${formatCount(chart.latestBase ?? 0)} ${idle}, too few for a share` : chart.noRequests ? `no ${idle}` : "no value") : undefined}
                    tickValues={chart.unit === "bytes-per-second" ? bytesRateTicks : undefined}
                  />
                  {#if share && chart.thinIntervals > 0}
                    <p class="note chart-pool" data-testid="graph-pool">Gaps: fewer than {MIN_SHARE_BASE} {idle} within the hour.</p>
                  {/if}
                {/if}
              </section>
            {/each}
          </div>
        {/if}
        {#if curated.hidden.length > 0}
          <p class="note" data-testid="curated-hidden">Waiting for data: {curated.hidden.map((c) => c.title).join(", ")}. A graph needs two refreshes to draw a line.</p>
        {/if}
      </section>
    {/if}
    <p class="note"><a href={countersHref(["all"], "#/graphs")} data-testid="graphs-show-all">All counters</a></p>
  {:else}
    <p class="note"><a href="#/graphs" data-testid="graphs-show-default">Key graphs</a></p>
  {/if}

  {#if view === null && graphs.error}
    <LoadError error={graphs.error} noun="the graphs" onretry={() => { logRequested = true; return graphs.refresh(); }} />
  {:else if view === null}
    <p class="loading">Loading graphs…</p>
  {:else if view.names.length === 0}
    {#if !showAll}
      <!-- The default view with nothing pinned: the key graphs above are the page. -->
    {:else if search === ""}
      <p class="note" data-testid="graphs-live-warming">
        The graphs fill in as samples arrive, one per refresh.
      </p>
    {:else}
      <p class="note" data-testid="graphs-no-match">No counter matches this filter.</p>
    {/if}
  {:else}
    {#if view.historyNote !== null}
      <p class="note" data-testid="graphs-history-note">{view.historyNote}</p>
    {/if}
    <div class="charts">
      {#each rendered as chart (chart.name)}
        {@const values = plotted(chart.series)}
        <section class="card chart-card" data-testid="graph-card-{chart.name}">
          <div class="chart-head">
            <h2 class="card-title chart-title" title={chart.title}>{chart.title}</h2>
            <p class="chart-figure">
              <span class="metric-label">Latest</span>
              <span class="chart-figure-value" data-testid="graph-latest" title={latestTitle(chart.timestamps, chart.series)}>{formatSample(latestForDisplay(chart.series), chart.isRate)}</span>
              {#if serverWide.has(chart.name)}<ScopeChip label="whole server" />{/if}
              {#if chart.liveOnly}
                <span class="badge badge-outline live-only-tag" data-testid="graph-live-only">Live only<span class="visually-hidden">{LIVE_ONLY_SUFFIX}</span></span>
              {/if}
            </p>
          </div>
          {#if !showAll}
            <button type="button" class="control btn btn-secondary btn-compact remove" aria-label="Remove {chart.name}" onclick={() => setPinned(pinned.filter((n) => n !== chart.name))}>Remove</button>
          {/if}
          {#if chart.samples < MIN_SAMPLES}
            <p class="note chart-collecting" data-testid="graph-collecting">Collecting samples. The first point arrives after one minute.</p>
          {:else}
            <TimeSeriesChart
              title={chart.title}
              timestamps={chart.timestamps}
              series={[{ label: chart.title, data: chart.series }]}
              height={160}
              aspect={CHART_ASPECT}
              maxHeight={CHART_MAX_HEIGHT}
              showLegend={false}
              formatValue={chart.isRate ? formatRate : undefined}
              unit={chart.isRate ? "per second" : ""}
              markers={chart.markers}
            />
          {/if}
          <p class="note summary">
            Min: {values.length === 0 ? "—" : formatSample(Math.min(...values), chart.isRate)}
            · Max: {values.length === 0 ? "—" : formatSample(Math.max(...values), chart.isRate)}
          </p>
          {#if chart.liveSince !== null}
            <p class="note" data-testid="graph-live-since">
              Live since {formatClock(chart.liveSince * 1000)}.
            </p>
          {/if}
          <details>
            <summary>Raw data</summary>
            <table class="data-raw">
              <thead><tr><th scope="col">Time</th><th scope="col">Value</th></tr></thead>
              <tbody>
                {#each chart.timestamps as ts, i (ts)}
                  <tr>
                    <td>{formatClock(ts * 1000)}</td>
                    <td>{formatSample(chart.series[i] ?? null, chart.isRate)}</td>
                  </tr>
                {/each}
              </tbody>
            </table>
          </details>
        </section>
      {/each}
    </div>
    {#if remaining > 0}
      <button
        type="button"
        class="control btn btn-secondary show-more"
        data-testid="graphs-show-more"
        onclick={() => (shownCount += PAGE_SIZE)}
      >
        Show {PAGE_SIZE} more ({remaining} remaining)
      </button>
    {/if}
  {/if}
</div>

<style>
  .graphs-history-failed {
    margin-bottom: var(--ps-space-md);
  }

  .graphs-history-details summary {
    cursor: pointer;
  }

  .curated {
    margin-bottom: var(--ps-space-lg);
  }
  /* The note about charts without data sits below the charts, not on them. */
  .curated > .charts:not(:last-child) {
    margin-bottom: var(--ps-space-md);
  }
  .add-list {
    margin: 0 0 var(--ps-space-md);
    padding: 0;
    list-style: none;
  }
  .add-list .control {
    font-family: var(--ps-font-mono);
    white-space: normal;
    overflow-wrap: anywhere;
    max-width: 100%;
  }
  /* Charts share the full width, at most three to a row: a wide window
     makes them larger (their height follows their width), not flatter. A
     chart is never wider than the page, so a narrow or zoomed window shows
     one chart per row, whole. */
  .charts {
    display: grid;
    grid-template-columns: repeat(
      auto-fit,
      minmax(min(100%, max(320px, calc((100% - 2 * var(--ps-space-md)) / 3))), 1fr)
    );
    gap: var(--ps-space-md);
  }
  .summary {
    margin: var(--ps-space-xs) 0;
  }
  /* A graph card: the title in two lines at most, at the same height in
     every card, "Latest" on its own line under it, and the plot below, so
     the plots of a row line up. */
  .chart-card {
    display: flex;
    flex-direction: column;
  }
  .chart-head {
    margin-bottom: var(--ps-space-sm);
  }
  .chart-title {
    --chart-title-line: 1.3;
    margin-bottom: var(--ps-space-xs);
    min-width: 0;
    overflow-wrap: anywhere;
    line-height: var(--chart-title-line);
    height: calc(2em * var(--chart-title-line));
    display: -webkit-box;
    -webkit-box-orient: vertical;
    -webkit-line-clamp: 2;
    line-clamp: 2;
    overflow: hidden;
  }
  .legend-key {
    display: inline-block;
    width: 1.5em;
    vertical-align: middle;
    margin-left: var(--ps-space-xs);
  }
  .legend-average {
    border-top: 2px dashed var(--ps-chart-ref);
  }
  .legend-restart {
    width: 0;
    height: 1em;
    border-left: 1px dotted var(--ps-text-secondary);
    margin: 0 var(--ps-space-xs);
  }
  /* As wide as its word: the card is a column that would stretch it. */
  .remove {
    align-self: flex-start;
  }
  .chart-collecting {
    margin: var(--ps-space-md) 0;
  }
  /* The newest interval, small, under the range's figure. */
  .chart-latest {
    margin: 0;
  }
  .chart-figure {
    display: flex;
    align-items: baseline;
    gap: var(--ps-space-xs);
    margin: 0;
  }
  .chart-figure-value {
    font-size: var(--ps-font-size-xl);
    font-weight: 600;
    font-variant-numeric: tabular-nums;
    color: var(--ps-text);
  }
  /* The live-only tag sits at the end of the "Latest" line, on its baseline. */
  .live-only-tag {
    margin-left: auto;
    align-self: center;
  }
  .chart-figure-none {
    font-size: var(--ps-font-size-sm);
    font-weight: 400;
    color: var(--ps-text-secondary);
  }
  .control-label {
    color: var(--ps-text-secondary);
  }
  .show-more { margin-top: var(--ps-space-md); }
</style>

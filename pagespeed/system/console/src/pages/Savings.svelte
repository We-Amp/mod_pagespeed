<!--
  SPDX-License-Identifier: Apache-2.0
  Copyright (c) 2024-2026 We-Amp B.V.
-->

<script module lang="ts">
  import { LIVE_POLL_SECONDS, liveSeries, pushSample, SAVINGS_GROUP, SAVINGS_SERIES } from "$lib/utils/live-series";
  import { tick } from "svelte";
  import { markProgrammaticFocus } from "$lib/utils/programmatic-focus";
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
  import { MASKED_HOST, MASKED_HOST_NOTE, moduleHostRow, mostlyOf, notSplitRemainder } from "$lib/utils/module-host-savings";
  import { HostSplitState } from "$lib/recent-reads.svelte";
  // Savings follows the reader's questions, in full-width rows: how much
  // (what visitors received, then the optimizer's cache and the optimizer's
  // own count, each in bytes with its window and its read), over time (a
  // live chart from the poll this page already runs), by host, where CSS,
  // JavaScript and image requests were answered from, what is holding
  // savings back, and how these figures are counted. No two figures are
  // ever silently added together.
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
  import BytesTable from "$lib/BytesTable.svelte";
  import RefreshNotice from "$lib/RefreshNotice.svelte";
  import TimeSeriesChart from "$lib/TimeSeriesChart.svelte";
  import { mergeSavings, SAVINGS_LOG_VARIABLES, savingsFromLog } from "$lib/utils/savings-history";
  import { dashArray, seriesToken } from "$lib/utils/chart-style";
  import { averageBytesRateText, bytesRateTicks, chartWindowLabel, rangeAverageRate, TOO_FEW_SAMPLES, valuedPoints } from "$lib/utils/chart-summary";
  import { formatBytes, formatCount, formatCountOf, formatIsoTitle, formatPercent, formatShare, formatSignedBytes, formatSignedBytesRate } from "$lib/utils/format";
  import {
    BYTES_PART,
    FILES_ANSWERED_NOTE,
    FILES_UNTYPED_SERVES_NOTE,
    filesAnswered,
    optimizerTable,
    requestClassesHead,
    requestClasses,
    savedByCacheTable,
    shareOf,
  } from "$lib/utils/savings-cards";
  import {
    deliveredFamilies,
    deliveredFamily,
    deliveredWindow,
    figure,
    requestsAvoided,
    sizesNotKnown,
    smallerByText,
    smallerText,
    type DeliveredFigure,
    windowLine,
    type DeliveredFamilyKey,
    withLiveSample,
    liveTailVars,
} from "$lib/utils/delivered";
  import { historyLead, hostShareNote, LEDGER_WINDOWS, ledgerNotAdded, ledgerRows, ledgerWindowOf, recentPeriods, recentPeriodsText, type LedgerRow, type LedgerWindow } from "$lib/utils/ledger";
  import { graphsView, isGraphsAbsent, isStatisticsLogOff, type GraphsView } from "$lib/utils/graphs-view";
  import { useConsole } from "$lib/api/context";
  import {
    availabilityText,
    MIN_OPTIMIZER_VERSION,
    moduleSummary,
    optimizerServes,
    overviewScopeLine,
    overviewVerdict,
    sampleOverview,
    toSnapshot,
    variablesOf,
  } from "$lib/utils/overview";
  import {
    daemonSavedRaw,
    moduleSavedRaw,
    moduleSavingsByType,
    moduleSavingsTotal,
    optimizedCopyHitRate,
    savingsSplit,
    servedOptimizedText,
    SPLIT_PART,
    splitSummaryText,
  } from "$lib/utils/savings";
  import { COLUMNS, COLUMNS_SHORT, REWRITE_TIME_NOTE, TERMS, capitalize } from "$lib/data/terms";
  import { SAVINGS_QUALIFIER, notServedNote, serveSavingsView } from "$lib/utils/serve-savings";
  import { reportsHtmlCache } from "$lib/utils/cache-answered";
  import { SPLIT_TEXT } from "$lib/data/split-text";
  import { activeLensHost } from "$lib/host-lens.svelte";
  import { withLens } from "$lib/utils/host-lens";
  import { consoleHostName, hostRow, hostSavingsView, siteRow } from "$lib/utils/host-savings";
  import { serveClock, sinceLabel, sinceSentence, startedWord, twoClocksNote } from "$lib/utils/since";
  import { globalConsoleHref } from "$lib/utils/urls-api";
  import { moduleCountsWholeServer, scopeChipShown } from "$lib/utils/scope-chip";
  import { replaceViewParams } from "$lib/utils/view-address";
  import { toRatesPerSecond } from "$lib/utils/graph-series";
  import { ALREADY_GOOD, DUE_TO_LOAD, loadFixText, loadSkips, NOT_OPTIMIZED, reasonCount, reasonRows, reasonLogsHref } from "$lib/utils/not-optimized";
  import { optionValue, parseConfigText, type ParsedConfig } from "$lib/utils/config-text";

  const { api, scope, lens } = useConsole();
  const lowerFirst = (s: string): string => s.charAt(0).toLowerCase() + s.slice(1);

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

  // The module's saving by host (whole-server console only): at most one read a minute.
  const hostSplit = new HostSplitState(() => api.getSavingsByHost());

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
  // A section this page does not have leaves the address, with its reason.
  if (linkedSection !== null && linkedSection !== "holding-back") replaceViewParams({ section: null, reason: null });
  let scrollPending = linkedSection === "holding-back";
  async function scrollToReasonWhenRendered(): Promise<void> {
    for (let i = 0; i < 3 && poll.loading; i++) await tick();
    await tick();
    const row = linkedReason === null ? null : document.getElementById(`reason-${linkedReason}`);
    // The section's heading renders with the first answer, after the shell
    // has focused the page: it takes the focus now, without a focus box.
    const heading = document.getElementById("savings-holding-back-heading");
    if (heading !== null) {
      if (!heading.hasAttribute("tabindex")) heading.setAttribute("tabindex", "-1");
      markProgrammaticFocus(heading);
      heading.focus({ preventScroll: true });
    }
    (row ?? document.getElementById("savings-holding-back"))?.scrollIntoView({ block: "start" });
  }

  const poll = usePolling(
    () =>
      sampleOverview(api, Date.now, { messages: false }).then((sample) => {
        const snap = toSnapshot(sample, daemonView);
        // Not awaited: the history is an extra line on one card, and the page
        // must not wait for it to show its figures.
        if (sample.module.ok) void readLog();
        if (sample.module.ok && scope.isGlobal) {
          // The ledger's module figure of this sample goes with the split: the split is set against it.
          const base = deliveredFamilies(variablesOf(sample.module.data)).find((f) => f.key === "module")?.total ?? null;
          hostSplit.read(base);
        }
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
        lens.observe(hostSavingsView(snap.daemonStats?.serve_savings_by_host)?.hosts.map((r) => r.host) ?? []);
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

  let avoided = $derived(vars ? requestsAvoided(vars) : []);
  let hitRate = $derived(vars ? optimizedCopyHitRate(vars) : null);
  let reasons = $derived(reasonRows(vars, updatedAt ?? undefined, NOT_OPTIMIZED));
  // A count that asks for nothing is a line of its own under the reasons.
  let toFix = $derived(reasons?.filter((r) => r.reason.note !== true) ?? []);
  let reasonNotes = $derived(reasons?.filter((r) => r.reason.note === true) ?? []);
  let good = $derived(reasonRows(vars, updatedAt ?? undefined, ALREADY_GOOD) ?? []);
  // Images skipped under load: the base always, the fix only when they are worth a change.
  let load = $derived(loadSkips(vars));
  let serveView = $derived(serveSavingsView(daemonView?.daemonStats?.serve_savings));
  // The pointer to the HTML cache page only where the server reports one (unknown until the statistics answer).
  let notServed = $derived(serveView ? notServedNote(serveView.notServed, vars === null || reportsHtmlCache(vars, false)) : null);
  // A family this module version does not count gets one line at the foot, not a figure.
  let unreportedFamilies = $derived((delivered ?? []).filter((f) => !f.reported));
  let optTable = $derived(optimizerTable(serveView));
  let classes = $derived(requestClasses(daemonView?.daemonStats ?? null));
  let files = $derived(vars ? filesAnswered(vars) : null);
  let filesHeading = $derived(
    files?.mode === "all-in-place" ? "Where requests were answered from" : "Where CSS, JavaScript and image requests were answered from",
  );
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
  // The live counters end the log, so the recorded history runs up to now.
  // A console's log is of the same scope as its counters, on a per-host console too (liveTailVars).
  let historyLog = $derived(withLiveSample(logView, liveTailVars(logView, vars, scope.isGlobal), sampleAt));
  let historyToNow = $derived(historyLog !== logView);
  let historyWindow = $derived(deliveredWindow(historyLog));
  // The last day and the last week of that history, as far as the log reaches.
  let recent = $derived(sampleAt === null ? null : recentPeriods(historyLog, sampleAt));
  let recentLines = $derived(recent === null || sampleAt === null ? [] : recentPeriodsText(recent, sampleAt, historyToNow));
  // The module's split by host: every listed host and the rest, or under the
  // host filter that host alone (when it is listed by name). It is set
  // against the ledger's since-start row as it stood when the split was
  // read (the split is read far less often than the row), so traffic since
  // the split's read is no gap in it. The host behind most of the figure is
  // named by its share of the row as it is shown now: after a burst from
  // another host it no longer holds most of it. Named under the host filter
  // too: the ledger's row is the whole server's there as well.
  let moduleWhole = $derived(delivered?.find((f) => f.key === "module")?.total ?? null);
  let splitWhole = $derived(hostSplit.base ?? moduleWhole);
  let splitMostly = $derived(mostlyOf(hostSplit.split, moduleWhole));
  let splitRows = $derived.by((): Array<{ key: string; label: string; figure: DeliveredFigure }> | null => {
    if (hostSplit.split === null || hostSplit.split.hosts.length === 0) return null;
    if (lensHost !== null) {
      const row = moduleHostRow(hostSplit.split, lensHost);
      return row === null ? null : [{ key: row.host, label: row.host, figure: row.total }];
    }
    const rows = hostSplit.split.hosts.map((h) => ({ key: h.host, label: h.host, figure: h.total }));
    if (hostSplit.split.other !== null) {
      const n = hostSplit.split.other.hosts;
      rows.push({ key: " other", label: `${n === 1 ? "1 other host" : `${n} other hosts`}`, figure: hostSplit.split.other.total });
    }
    // Hosts without statistics of their own are in the figure, not in the split.
    const rest = notSplitRemainder(hostSplit.split, splitWhole);
    if (rest !== null) rows.push({ key: " not split", label: "Not split by host", figure: rest });
    return rows;
  });
  let moduleStart = $derived.by(() => {
    const v = vars === null ? undefined : num(vars, "process_start_ms");
    return v !== undefined && v > 0 ? v : null;
  });
  let moduleStarted = $derived(startedWord(vars));
  // The optimizer's figures on this page are its serve counters.
  let optimizerClock = $derived(serveClock(daemonView?.daemonStats));
  let moduleSince = $derived(sampleAt !== null ? sinceLabel(moduleStart, sampleAt) : null);
  let optimizerSince = $derived(sampleAt !== null ? sinceLabel(optimizerClock.startMs, sampleAt) : null);
  // The window each card states and marks (data-window), in its own clock.
  let moduleWindow = $derived(lowerFirst(sinceSentence(moduleSince, "web server", sampleAt ?? Date.now(), moduleStarted)));
  let optimizerWindow = $derived(lowerFirst(sinceSentence(optimizerSince, optimizerClock.event, sampleAt ?? Date.now())));
  let clocksNote = $derived(sampleAt === null ? null : twoClocksNote(moduleStart, optimizerClock, sampleAt, moduleStarted));

  // The page's one window (window= in the address): since each source
  // started, or the history the statistics log holds. Only the module's
  // figures are logged; the optimizer's keep their own clock and say so.
  let windowKey = $state<LedgerWindow>(ledgerWindowOf(router.params.get("window")));
  function chooseWindow(w: LedgerWindow): void {
    windowKey = w;
    replaceViewParams({ window: w === "history" ? "history" : null });
  }
  let historyShown = $derived(windowKey === "history" && historyWindow.kind === "data");
  // The module-counted cards' window, in words, and whether it is too early for their shares.
  let shownWindow = $derived(historyWindow.kind === "data" && historyShown ? `Over ${lowerFirst(historyWindow.spanText)} of recorded history${historyToNow ? ", up to now" : ""}` : capitalize(moduleWindow));
  let shownWarming = $derived(!historyShown && (moduleSince?.warming ?? false));
  let windowFamilies = $derived(historyWindow.kind === "data" && historyShown ? historyWindow.families : delivered);
  let shownModuleFamily = $derived(windowFamilies?.find((f) => f.key === "module") ?? null);
  let shownCacheFamily = $derived(windowFamilies?.find((f) => f.key === "optimizer-cache") ?? null);
  let cacheTable = $derived(shownCacheFamily ? savedByCacheTable(shownCacheFamily) : null);
  // A per-host console: the optimizer's figures for this site, never the whole server's as its own.
  let siteServes = $derived(scope.isGlobal ? null : (site?.row ?? null));
  let ledgerOptimizer = $derived.by(() => {
    if (historyShown || daemonView?.daemon !== "ok" || daemonView.daemonStatsUnsupported) return null;
    if (!scope.isGlobal) {
      return siteServes === null ? null : { original: siteServes.original, saved: siteServes.saved, parts: null, host: site?.host ?? siteServes.host };
    }
    if (!serveView?.total) return null;
    const parts =
      optTable?.split && optTable.coverage === null && optTable.optimization !== null && optTable.compression !== null
        ? { optimization: optTable.optimization, compression: optTable.compression }
        : null;
    return { original: serveView.total.original, saved: serveView.total.saved, parts, host: null };
  });
  let ledger = $derived(ledgerRows({ module: shownModuleFamily, cache: shownCacheFamily, optimizer: ledgerOptimizer }));
  // The lead is the Overview's sentence, from the same figures, in the same words.
  let ledgerLead = $derived.by((): string | null => {
    if (historyShown && historyWindow.kind === "data") {
      return historyLead(historyWindow.spanText, shownModuleFamily?.total ?? null, shownCacheFamily?.total ?? null, historyToNow);
    }
    if (summary === null || sampleAt === null || moduleError !== null) return null;
    const verdict = overviewVerdict({
      wholeServer: scope.isGlobal,
      at: sampleAt,
      down: false,
      lastAnswerAt: null,
      module: { summary, startMs: moduleStart, started: moduleStarted },
      optimizer: {
        availability: daemonView?.daemon ?? "transient",
        serves: daemonView?.daemon === "ok" ? optimizerServes(daemonView.daemonStats) : null,
        ...optimizerClock,
        site: siteServes === null ? null : { host: siteServes.host, saved: siteServes.saved, hits: siteServes.hits, original: siteServes.original },
      },
    });
    return verdict.state === "working" && verdict.text.startsWith("Working. ") ? verdict.text.slice("Working. ".length) : null;
  });
  /** A row's source and window, under its name. */
  function rowWindow(row: LedgerRow): string {
    if (historyShown && historyWindow.kind === "data" && row.clock === "web server") return `${historyWindow.spanText} of recorded history${historyToNow ? ", up to now" : ""}`;
    return capitalize(row.clock === "web server" ? moduleWindow : optimizerWindow);
  }
  function rowWarming(row: LedgerRow): boolean {
    if (historyShown && row.clock === "web server") return false;
    return (row.clock === "web server" ? moduleSince?.warming : optimizerSince?.warming) ?? false;
  }
  /** Why a row has no figure, in words. */
  function rowEmpty(row: LedgerRow): string {
    if (row.key !== "optimizer") return nothingSent[row.key];
    if (historyShown) return `Not in the recorded history: the optimizer keeps its own count${optimizerClock.event === "optimizer" ? ", since it started" : ""}.`;
    if (availability) return `${availability.word}. ${availability.detail}`;
    if (daemonView?.daemon === "ok" && daemonView.daemonStatsUnsupported) return "This optimizer version does not report its savings.";
    if (!scope.isGlobal) return `No responses counted for ${ownHost ?? "this host"} since the ${optimizerClock.event} started.`;
    return "The optimizer has not served anything yet.";
  }
  // A server that keeps no per-host statistics gives a host's console the whole server's counters.
  let moduleWholeServer = $derived(moduleCountsWholeServer(scope.isGlobal, scope.config?.perHostStatistics));
  let moduleScopeLabel = $derived<"this host" | "whole server">(moduleWholeServer ? "whole server" : "this host");
  // The module's rewrites do not follow the host lens; the optimizer card's
  // totals cover the whole server (its host row says "this host" itself).
  let moduleChip = $derived(scopeChipShown(moduleWholeServer, scope.isGlobal, lensHost !== null));
  let optimizerChip = $derived(scopeChipShown(true, scope.isGlobal, lensHost !== null));
  let wholeServerHref = $derived(openHref(globalConsoleHref(api.basePath, "#/savings"), wholeServerReach.state));
  let split = $derived(
    savingsSplit(daemonView?.daemonStats?.serve_savings, daemonView?.daemonStats?.verdicts),
  );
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
  // The host's figures and the per-host table: their own section, first while a host is selected.
  let hostFiguresShown = $derived(
    focusHost !== null && daemonView?.daemon === "ok" && !daemonView.daemonStatsUnsupported && (byHost !== null || lensHost !== null),
  );
  let byHostShown = $derived(hostFiguresShown || hostTable !== null);
  // Nothing counted anywhere yet: one sentence instead of empty cards.
  let quiet = $derived(
    summary !== null &&
      total !== null &&
      !(summary.active || total.saved > 0) &&
      !(delivered ?? []).some((f) => f.total.counted) &&
      !serveView?.total,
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
  // Answered from the optimizer's cache, with or without a size counted; 0 where the module does not count them.
  let cacheAnswers = $derived(summary?.servedByOptimizer ?? 0);
  let nothingSent = $derived<Record<DeliveredFamilyKey, string>>({
    ...NOTHING_SENT,
    "optimizer-cache":
      cacheAnswers > 0
        ? historyShown
          ? "The recorded history holds no size of an answer from the optimizer's cache."
          : sizesNotKnown(cacheAnswers)
        : daemonView?.daemon === "not-configured" || daemonView?.daemon === "unsupported"
          ? NO_OPTIMIZER
          : NOTHING_SENT["optimizer-cache"],
  });
  const NOT_ONE_SCALE = "Bars are not on one scale: each is 100% of its own original.";
  // Section 4's parts: an optimized copy solid, a stored original hatched, the origin an outline.
  const FILES_PART: Record<string, string> = { optimized: "part-1", original: "part-2", origin: "part-neutral" };

  const NO_TRAFFIC: Record<string, string> = {
    css: "No CSS seen yet.",
    js: "No JavaScript seen yet.",
    image: "No images seen yet.",
  };

  function toggleAutoRefresh() {
    if (poll.autoRefresh) poll.stop();
    else poll.start();
  }

  // On a per-host console the optimizer's series is the whole server's: its name says so.
  let CHART_LABELS = $derived<Record<string, string>>({
    "module.bytes_saved": TERMS.rewriteTimeSavings,
    "optimizer.bytes_saved": scope.isGlobal ? TERMS.countedByOptimizer : `${TERMS.countedByOptimizer}, whole server`,
  });

  /** A series' figure beside its name: its average over the drawn range, never one (possibly 5 s) sample. */
  function averageSeriesValue(timestamps: ReadonlyArray<number>, data: ReadonlyArray<number | null>): string {
    const v = rangeAverageRate(timestamps, data);
    if (v !== null) return averageBytesRateText(v);
    return valuedPoints(data) > 0 ? TOO_FEW_SAMPLES : "—";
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
    const series = [
        ...Object.keys(CHART_LABELS).map((name) => ({ label: CHART_LABELS[name], data: rate(name) })),
        // Delivered: the rate of the originals minus the rate of what was
        // sent, each a counter that only grows. The difference is negative
        // while responses go out larger than their originals; a cumulative
        // saving would lose those intervals as counter resets.
        {
          label: TERMS.savedByModule,
          data: difference(rate("module.delivered_original"), rate("module.delivered_sent")),
        },
      // A series without one value has nothing to draw or average: it is left out, not listed as "no data".
    ].filter((s) => valuedPoints(s.data) > 0);
    return series.length > 0 ? { timestamps: view.timestamps, series } : null;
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
    <!-- With a host selected its figures lead, and the rest follows under a
         head that says it is not filtered. -->
    {#if lensHost !== null && byHostShown}
      {@render byHostSection()}
      <h2 class="section-title whole-server-head" data-testid="savings-whole-server">Whole-server figures (not filtered)</h2>
    {/if}

    <!-- 1. How much: what visitors received, then the two cards in bytes. -->
    <section class="savings-section" data-testid="savings-how-much" aria-labelledby="savings-how-much-heading">
      <h2 class="section-title" id="savings-how-much-heading">How much</h2>
      {#if clocksNote}<p class="note" data-testid="savings-clocks">{clocksNote}</p>{/if}
      {#if vars}
        <RefreshNotice error={moduleError} {updatedAt} nextAt={poll.nextAt} />
      {:else if moduleError}
        <LoadError error={moduleError} noun="the module statistics" onretry={() => poll.refresh()} testid="savings-module-error" />
      {/if}
      {#if quiet}
        <div class="card onboarding" data-testid="savings-empty">
          <p class="onboarding-title">No traffic yet.</p>
          <p>Once this web server serves pages, this page shows what the module's
            rewriting and the optimizer's cache save.</p>
        </div>
      {/if}
      <!-- The ledger: every figure of what visitors received, one row per source, in the page's one window. -->
      <section class="card ledger-card reads-across-container" data-testid="savings-ledger" aria-labelledby="savings-ledger-heading">
        <div class="card-head">
          <h3 class="card-title" id="savings-ledger-heading">{TERMS.savingsLedger} <ScopeChip label={moduleScopeLabel} shown={moduleChip} /></h3>
          <div class="control-group" role="group" aria-label="Window" data-testid="savings-window">
            {#each LEDGER_WINDOWS as w (w.key)}
              <button
                type="button"
                class="btn btn-secondary btn-compact"
                data-testid="savings-window-{w.key}"
                aria-pressed={w.key === "history" ? historyShown : !historyShown}
                disabled={w.key === "history" && historyWindow.kind !== "data"}
                onclick={() => chooseWindow(w.key)}
                >{w.key === "history" && historyWindow.kind === "data" ? `${w.label}, ${lowerFirst(historyWindow.spanText)}` : w.label}</button
              >
            {/each}
          </div>
        </div>
        {#if historyWindow.kind === "no-log"}
          <p class="note" data-testid="savings-delivered-no-log">
            No recorded history: statistics logging is off or has not written yet. With <code>StatisticsLogging on</code>
            and a log directory (<code>LogDir</code>), this page also shows the module's figures over the history the log holds,
            restarts included.
          </p>
        {:else if windowKey === "history" && !historyShown && logSettled}
          <p class="note" data-testid="savings-window-no-history">The statistics log holds no savings yet, so the figures are since counting started.</p>
        {/if}
        {#if ledgerLead}
          <p class="lead-line" data-testid="savings-ledger-lead">{ledgerLead}</p>
        {/if}
        <!-- Five columns are wider than a phone: the table scrolls inside its own named region, not the page. -->
        <!-- svelte-ignore a11y_no_noninteractive_tabindex -->
        <div class="table-scroll" role="region" aria-label="Sizes, {TERMS.savingsLedger}" tabindex="0">
          <table class="data-inline breakdown reads-across ledger card-table" data-testid="savings-ledger-table" aria-labelledby="savings-ledger-heading">
            <thead>
              <tr>
                <th scope="col">Source</th>
                <th scope="col" class="num">{COLUMNS.original}</th>
                <th scope="col" class="num">{COLUMNS.sent}</th>
                <th scope="col" class="num">{COLUMNS.saved}</th>
                <th scope="col" class="num">{COLUMNS.smallerBy}</th>
              </tr>
            </thead>
            <tbody>
              {#each ledger as row (row.key)}
                <tr data-testid="ledger-row-{row.key}">
                  <th scope="row" class="wrap-cell" data-label="Source">
                    <span class="ledger-name">{row.label}</span>{#if row.host}{" "}<ScopeChip label="this host" />{/if}
                    <span class="ledger-basis">{row.basis}. {rowWindow(row)}.</span>
                  </th>
                  {#if row.figure !== null && row.figure.counted}
                    <td class="num" data-label={COLUMNS.original}>{formatBytes(row.figure.original)}</td>
                    <td class="num" data-label={COLUMNS.sent}>{formatBytes(row.figure.sent)}</td>
                    <td class="num" data-label={COLUMNS.saved}>{formatSignedBytes(row.figure.saved)}</td>
                    <td class="num" data-label={COLUMNS.smallerBy} data-testid="ledger-share-{row.key}">{rowWarming(row) ? TOO_EARLY : smallerText(row.figure)}</td>
                  {:else}
                    <td class="note wrap-cell" colspan="4" data-testid="ledger-empty-{row.key}">{rowEmpty(row)}</td>
                  {/if}
                </tr>
                {#if row.parts !== null && row.figure?.counted}
                  <tr class="part-row" data-testid="ledger-part-optimization">
                    <th scope="row" class="wrap-cell" data-label="">of which by optimization <span class="ledger-basis">Smaller files: recompressed images, minified CSS and JavaScript.</span></th>
                    <td class="num"></td>
                    <td class="num"></td>
                    <td class="num" data-label={COLUMNS.saved}>{formatSignedBytes(row.parts.optimization)}</td>
                    <td class="num"></td>
                  </tr>
                  <tr class="part-row" data-testid="ledger-part-compression">
                    <th scope="row" class="wrap-cell" data-label="">of which by compression <span class="ledger-basis">Stored gzip or brotli copies sent instead of uncompressed ones.</span></th>
                    <td class="num"></td>
                    <td class="num"></td>
                    <td class="num" data-label={COLUMNS.saved}>{formatSignedBytes(row.parts.compression)}</td>
                    <td class="num"></td>
                  </tr>
                {/if}
              {/each}
            </tbody>
          </table>
        </div>
        {#each ledger.filter((r) => r.key === "optimizer" && r.host !== null && r.figure?.counted) as r (r.key)}
          <p class="note" data-testid="savings-ledger-host-share">{hostShareNote(r.host ?? "")}</p>
        {/each}
        {#if ledgerNotAdded(ledger)}
          <p class="note" data-testid="savings-ledger-not-added">{ledgerNotAdded(ledger)}</p>
        {/if}
        <!-- A figure this module does not count is said under the ledger it would be a row of. -->
        {#each unreportedFamilies as family (family.key)}
          <p class="note" data-testid="savings-delivered-{family.key}-unreported">{family.label}: this module version does not count it.</p>
        {/each}
        {#if !scope.isGlobal && siteServes !== null && serveView?.total}
          <p class="note" data-testid="savings-ledger-whole-server">
            {TERMS.countedByOptimizer} here is this host's row of the optimizer's per-host figures; for the whole server it is
            {formatSignedBytes(serveView.total.saved)} of {formatBytes(serveView.total.original)}.
          </p>
        {/if}
        {#if historyShown}
          {#each recentLines as line (line.key)}
            <p class="note" data-testid="savings-recent-{line.key}">{line.text}</p>
          {/each}
          <p class="note" data-testid="savings-ledger-history-note">{HISTORY_NOTE}</p>
        {/if}
        {#if splitRows !== null && !historyShown && shownModuleFamily?.total.counted}
          <!-- The module's saving by host, since the web server started: the top hosts, then the rest,
               only under a module row that has counted something. -->
          <!-- svelte-ignore a11y_no_noninteractive_tabindex -->
          <div class="table-scroll" role="region" aria-labelledby="savings-module-by-host-head" tabindex="0">
            <!-- The heading names the split's window (since the start) and its scope: every host, or the filtered one. -->
            <p class="minor-title" id="savings-module-by-host-head">
              {#if lensHost === null}{TERMS.savedByModule}, by host across the whole server, since the web server started or reloaded{#if splitMostly}:{" "}<span
                    class="muted"
                    data-testid="savings-module-mostly">mostly {splitMostly.host}, {splitMostly.share}</span
                  >{/if}{:else}{TERMS.savedByModule} for {lensHost}, since the web server started or reloaded{#if splitMostly}{" "}<span
                    class="muted"
                    data-testid="savings-module-mostly">(whole server: mostly {splitMostly.host}, {splitMostly.share})</span
                  >{/if}{/if}
            </p>
            <table class="data-inline breakdown reads-across card-table" data-testid="savings-module-by-host" aria-labelledby="savings-module-by-host-head">
              <thead>
                <tr><th scope="col">Host</th><th scope="col" class="num">{COLUMNS.original}</th><th scope="col" class="num">{COLUMNS.saved}</th><th scope="col" class="num">{COLUMNS.smallerBy}</th></tr>
              </thead>
              <tbody>
                {#each splitRows as r (r.key)}
                  <tr data-testid="savings-module-host-row">
                    <th scope="row" class="host-cell" data-label="Host">{#each nameSegments(r.label) as part, i (i)}{part}<wbr />{/each}</th>
                    <td class="num" data-label={COLUMNS.original}>{formatBytes(r.figure.original)}</td>
                    <td class="num" data-label={COLUMNS.saved}>{formatSignedBytes(r.figure.saved)}</td>
                    <td class="num" data-label={COLUMNS.smallerBy}>{moduleSince?.warming ? TOO_EARLY : smallerText(r.figure)}</td>
                  </tr>
                {/each}
              </tbody>
            </table>
          </div>
          {#if splitRows.some((r) => r.label.startsWith(MASKED_HOST))}
            <p class="note" data-testid="savings-module-masked-host">{MASKED_HOST_NOTE}</p>
          {/if}
        {:else if splitRows !== null && historyShown}
          <p class="note" data-testid="savings-module-by-host-history">
            The split by host covers only the time since the web server started or reloaded; the statistics log has no per-host counters.
          </p>
        {/if}
        <p class="note" data-testid="savings-ledger-work">
          {TERMS.rewriteTimeSavings} is work done, not what visitors received; it is under "How these figures are counted".
        </p>
      </section>
      {#if shownModuleFamily?.reported && shownModuleFamily.total.counted}
        <section
          class="card delivered-card reads-across-container"
          data-testid="savings-delivered-card"
          data-window={moduleWindow}
          data-source="module"
          aria-labelledby="savings-delivered-heading"
        >
          <div class="card-head">
            <h3 class="card-title" id="savings-delivered-heading">{TERMS.savedByModule}, by type <ScopeChip label={moduleScopeLabel} shown={moduleChip} /></h3>
            <p class="since window-line" data-testid="since-delivered">{shownWindow}</p>
          </div>
          <p class="note" data-testid="savings-delivered-intro">
            Counted on responses this web server sent as an optimized copy. Responses answered by a browser cache or a CDN are not counted.
          </p>
          {#if shownModuleFamily.anyLarger}
              <p class="note" data-testid="savings-delivered-module-larger">
                At least one type was sent larger than its originals; that counts as a negative saving here.
              </p>
            {/if}
            <!-- Five columns are wider than a phone: the table scrolls inside its own named region, not the page. -->
            <!-- svelte-ignore a11y_no_noninteractive_tabindex -->
            <div class="table-scroll" role="region" aria-label="Sizes, {shownModuleFamily.label}" tabindex="0">
              <table class="data-inline breakdown reads-across phone-grid" data-testid="savings-delivered-module-table" aria-label="{shownModuleFamily.label}, by type">
                <thead>
                  <tr><th scope="col">{COLUMNS.type}</th><th scope="col" class="num">{COLUMNS.original}</th><th scope="col" class="num">{COLUMNS.sent}</th><th scope="col" class="num">{COLUMNS.saved}</th><th scope="col" class="num"><span class="col-long">{COLUMNS.smallerBy}</span><span class="col-short" aria-hidden="true">{COLUMNS_SHORT.smallerBy}</span></th></tr>
                </thead>
                <tbody>
                  {#each shownModuleFamily.rows as row (row.key)}
                    <tr>
                      <th scope="row">{row.label}</th>
                      {#if row.counted}
                        <td class="num">{formatBytes(row.original)}</td>
                        <td class="num">{formatBytes(row.sent)}</td>
                        <td class="num">{formatSignedBytes(row.saved)}</td>
                        <td class="num">{shownWarming ? "too early" : smallerByText(row)}</td>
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
            <p class="note" data-testid="savings-delivered-module-basis">Sizes before compression.</p>
        </section>
      {/if}

      <!-- Card 1: the module's count of what the optimizer's cache saved, by type. -->
      {#if shownCacheFamily && cacheTable}
        <section
          class="card reads-across-container"
          data-testid="savings-cache-card"
          data-window={moduleWindow}
          data-source="module"
          aria-labelledby="savings-cache-heading"
        >
          <div class="card-head">
            <h3 class="card-title" id="savings-cache-heading">{TERMS.savedByOptimizerCache}, by type <ScopeChip label={moduleScopeLabel} shown={moduleChip} /></h3>
            <p class="since window-line">{shownWindow}</p>
          </div>
            <BytesTable table={cacheTable} testid="savings-cache-table" name={TERMS.savedByOptimizerCache} warming={shownWarming} />
            {#if shownCacheFamily.anyLarger}
              <p class="note" data-testid="savings-delivered-optimizer-cache-larger">
                At least one type was sent larger than its originals; that counts as a negative saving here.
              </p>
            {/if}
            <p class="note" data-testid="savings-cache-basis">
              Original is the origin's file in the same compression as the copy that was sent, so compression is not counted here.
              Only complete responses with an optimized copy are counted.
            </p>
            <p class="note">{NOT_ONE_SCALE}</p>
        </section>
      {/if}

      <!-- Card 2: the optimizer's own count, on its own clock. -->
      <section
        class="card optimizer-card reads-across-container"
        class:card-muted={!scope.isGlobal}
        data-testid="savings-optimizer-card"
        data-window={optimizerWindow}
        data-source="optimizer"
        aria-labelledby="savings-optimizer-heading"
      >
        <div class="card-head">
          <h3 class="card-title" id="savings-optimizer-heading">{TERMS.countedByOptimizer}, by type <ScopeChip label="whole server" shown={optimizerChip} /></h3>
        </div>
        {#if !scope.isGlobal}
          <p class="note" data-testid="optimizer-scope-note">
            The optimizer serves all hosts, so these are whole-server figures{#if focusRow !== null}; this host's own figure
              is its row in the ledger above{/if}. Per-host figures are on the
            {#if wholeServerHref}<a href={wholeServerHref}>whole-server console</a>{:else}whole-server console{/if}.
          </p>
        {/if}
        {#if daemonView?.daemon === "ok"}
          {#if daemonView.belowFloor}
            <p class="note" data-testid="savings-below-floor">
              This optimizer is older than {MIN_OPTIMIZER_VERSION}; its figures may be incomplete.
            </p>
          {/if}
          {#if daemonView.daemonStatsUnsupported}
            <p class="note" data-testid="savings-optimizer-outdated">
              This optimizer version does not report its savings.
            </p>
          {:else}
            {#if optTable && serveView?.total}
              <p class="since" data-testid="since-optimizer" title={optimizerSince?.iso ?? undefined}>
                {sinceSentence(optimizerSince, optimizerClock.event, sampleAt ?? Date.now())}
                {#if optimizerSince?.warming}<span class="badge badge-outline-warning" data-testid="warming-pill">{TERMS.tooEarly}</span>{/if}
              </p>
              {#if !optTable.split}
                <p class="note" data-testid="savings-optimizer-unsplit">{SPLIT_TEXT.notReported}</p>
              {/if}
              <BytesTable table={optTable} testid="savings-optimizer-table" name={TERMS.countedByOptimizer} warming={optimizerSince?.warming ?? false} />
              {#if optTable.coverage}
                <p class="note" data-testid="savings-optimizer-coverage">{optTable.coverage}</p>
              {/if}
              <p class="note" data-testid="savings-optimizer-basis">
                Original is the file as the origin has it, uncompressed, so compression counts as saving.
                A site that already compresses its responses would have saved part of this without the optimizer.
              </p>
              <p class="note">{NOT_ONE_SCALE}</p>
              {#if optimizerRegressed}
                <p class="note" data-testid="savings-optimizer-regression">
                  The optimizer served more bytes than the originals on some responses; those count as negative savings above.
                </p>
              {/if}
            {:else}
              <p class="note" data-testid="savings-optimizer-none">
                The optimizer has not served anything yet.
              </p>
            {/if}
            {#if classes}
              <!-- svelte-ignore a11y_no_noninteractive_tabindex -->
              <div class="table-scroll classes" role="region" aria-labelledby="savings-classes-head" tabindex="0">
                <p class="minor-title" id="savings-classes-head">{requestClassesHead(optimizerClock.event)} <ScopeChip label="whole server" shown={optimizerChip} /></p>
                <table class="data-inline breakdown" data-testid="savings-request-classes" aria-labelledby="savings-classes-head">
                  <thead>
                    <tr><th scope="col">Class</th><th scope="col" class="num">Requests</th></tr>
                  </thead>
                  <tbody>
                    {#each classes as c (c.key)}
                      <tr data-testid="savings-class-{c.key}">
                        <th scope="row" class="wrap-cell">{c.label}</th>
                        <td class="num">{formatCount(c.count)}</td>
                      </tr>
                    {/each}
                  </tbody>
                </table>
              </div>
            {/if}
          {/if}
        {:else if availability}
          <p class="note" data-testid="savings-optimizer-unavailable">
            {availability.word}. {availability.detail}
          </p>
        {/if}
        <p class="more"><a href="#/optimizer?section=cache">The optimizer's cache</a></p>
      </section>

      {#if avoided.length > 0}
        <p class="note" data-testid="savings-requests-avoided">
          Requests avoided: {avoided.map((a) => `${formatCount(a.count)} ${a.text}`).join(" · ")}
        </p>
      {/if}
      <p class="more"><a href="#/statistics">All statistics</a></p>
    </section>

    <!-- 2. Over time. -->
    <section class="card chart-card" data-testid="savings-chart-card" aria-labelledby="savings-over-time-heading">
      <h2 class="card-title" id="savings-over-time-heading">Over time</h2>
      <h3 class="minor-title" data-testid="savings-chart-window">
        Savings rate, {chartView ? lowerFirst(chartWindowLabel(chartView.timestamps)) : "collecting samples"}
      </h3>
      {#if chartView}
        <div class="chart-legend" data-testid="savings-chart-legend">
          {#each chartView.series as s, i (s.label)}
            <span class="chart-legend-item">
              <!-- The series' key: its colour and dash pattern, as the chart draws it. -->
              <svg class="chart-swatch" width="20" height="8" aria-hidden="true">
                <line x1="0" y1="4" x2="20" y2="4" style:stroke="var({seriesToken(i)})" stroke-width="2" stroke-dasharray={dashArray(i, chartView.series.length)} />
              </svg>
              {s.label}
              <span class="legend-key-label">average</span>
              <span class="legend-value num">{averageSeriesValue(chartView.timestamps, s.data)}</span>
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
      {#if logView?.kind === "data"}
        <p class="note" data-testid="savings-chart-log-note">The statistics log survives restarts and keeps a limited history.</p>
      {/if}
      {#if logFailed}
        <p class="note" data-testid="savings-chart-history-failed">The logged history could not be read, so the chart starts now.</p>
      {/if}
    </section>

    <!-- 3. By host (first, above, while a host is selected). -->
    {#if lensHost === null && byHostShown}
      {@render byHostSection()}
    {/if}

    <!-- 4. Where CSS, JavaScript and image requests were answered from. -->
    {#if files}
      <section
        class="card reads-across-container"
        data-testid="files-answered"
        data-window={moduleWindow}
        data-source="module"
        aria-labelledby="files-answered-heading"
      >
        <h2 class="card-title" id="files-answered-heading">{filesHeading}</h2>
        {#if hitRate}
          <p class="lead-line num" data-testid="savings-hit-rate" title={servedOptimizedText(hitRate.mode).tooltip}>
            {TERMS.servedOptimized}: {#if moduleSince?.warming}{TOO_EARLY}{:else}{shareOf(hitRate.served, hitRate.total)} of {servedOptimizedText(hitRate.mode).of}{/if}
          </p>
        {/if}
        <div class="split-bar files-bar" role="img" aria-label={files.rows.map((r) => `${r.label}: ${formatCount(r.count)}`).join(", ")}>
          {#each files.rows as r (r.key)}
            {#if r.count > 0}
              <span class="bar-fill {FILES_PART[r.key]}" style:flex-grow={r.count}></span>
            {/if}
          {/each}
        </div>
        <!-- svelte-ignore a11y_no_noninteractive_tabindex -->
        <div class="table-scroll" role="region" aria-label="Sent from" tabindex="0">
          <table class="data-inline breakdown reads-across" data-testid="files-answered-table" aria-label={filesHeading}>
            <thead>
              <tr><th scope="col">Sent from</th><th scope="col" class="num">Requests</th><th scope="col" class="num">Share</th></tr>
            </thead>
            <tbody>
              {#each files.rows as r (r.key)}
                <tr data-testid="files-answered-{r.key}">
                  <th scope="row"><span class="split-swatch {FILES_PART[r.key]}" aria-hidden="true"></span>{r.label}</th>
                  <td class="num">{formatCount(r.count)}</td>
                  <td class="num">{moduleSince?.warming ? TOO_EARLY : shareOf(r.count, files.total)}</td>
                </tr>
              {/each}
              <tr class="total-row">
                <th scope="row">Total</th>
                <td class="num" data-testid="files-answered-total">{formatCount(files.total)}</td>
                <td class="num"></td>
              </tr>
            </tbody>
          </table>
        </div>
        <p class="note" data-testid="files-answered-note">
          {files.mode === "optimizable"
            ? `${FILES_ANSWERED_NOTE}${files.servesTyped ? "" : ` ${FILES_UNTYPED_SERVES_NOTE}`}`
            : servedOptimizedText(files.mode).tooltip}
        </p>
        <p class="since" data-testid="since-hit-rate" title={moduleSince?.iso ?? undefined}>
          {sinceSentence(moduleSince, "web server", sampleAt ?? Date.now(), moduleStarted)}
          {#if moduleSince?.warming}<span class="badge badge-outline-warning" data-testid="warming-pill">{TERMS.tooEarly}</span>{/if}
        </p>
      </section>
    {/if}

    <!-- 5. What is holding savings back: one row per reason, with its fix. A
         section= link (the Overview's line, the unusable-resources tile)
         brings it, or one of its rows, into view. -->
    {#if reasons}
      <section class="card reads-across-container" id="savings-holding-back" data-testid="holding-back-card" aria-labelledby="savings-holding-back-heading">
        <h2 class="card-title" id="savings-holding-back-heading" data-page-focus={linkedSection === "holding-back" ? "" : undefined}>What is holding savings back <ScopeChip label={moduleScopeLabel} shown={moduleChip} /></h2>
        {#if toFix.length > 0}
          <ul class="reasons" data-testid="savings-reasons">
            {#each toFix as { reason, count } (reason.counter)}
              {@const logsHref = reasonLogsHref(reason)}
              {@const loadRow = reason.counter === DUE_TO_LOAD ? load : null}
              {@const noChange = loadRow !== null && !loadRow.worthChanging}
              <li id="reason-{reason.id}" data-testid="reason-{reason.id}">
                <span class="reason">{reason.label} <span class="num">{formatCount(count)}</span></span>
                <span class="note"
                  >{loadRow !== null ? loadFixText(loadRow) : reason.fix}{#if reason.option && config && !noChange}{" "}Now: {reason.option[0]}
                    {optionValue(config, reason.option[0]) ?? `${reason.option[1]} (default)`}.{/if}</span
                >
                {#if reason.snippets && !noChange}
                  <SnippetBlock id="reason-fix-{reason.id}" snippets={reason.snippets} />
                {/if}
                {#if logsHref}
                  <a href={logsHref} data-testid="reason-logs-{reason.id}">Which resources</a>
                {/if}
              </li>
            {/each}
          </ul>
        {:else}
          <p class="note" data-testid="savings-reasons-none">{reasonNotes.length > 0 ? "Nothing to change." : "None counted since the web server started or reloaded."}</p>
        {/if}
        {#each reasonNotes as { reason, count } (reason.counter)}
          <p class="note" id="reason-{reason.id}" data-testid="reason-{reason.id}">
            {reason.label}: {formatCount(count)}. {reason.fix} <a href={reasonLogsHref(reason)} data-testid="reason-logs-{reason.id}">Which files</a>
          </p>
        {/each}
        {#if good.length > 0}
          <p class="note" data-testid="savings-reasons-good">
            Nothing to do: {good.map((g) => `${g.reason.label}: ${formatCount(g.count)}`).join(" · ")}
          </p>
        {/if}
      </section>
    {/if}

    <!-- 6. How these figures are counted: closed until asked for. -->
    <details class="card counted reads-across-container" data-testid="savings-counted">
      <summary><h2 class="card-title counted-title">How these figures are counted</h2></summary>
      <section class="counted-part" data-testid="savings-module-card" aria-labelledby="savings-module-heading">
        <h3 class="minor-title" id="savings-module-heading">{TERMS.rewriteTimeSavings} <ScopeChip label={moduleScopeLabel} shown={moduleChip} /></h3>
        {#if rows && total && summary}
          <p class="note" data-testid="savings-module-note">
            A work counter, not a visitor figure. {REWRITE_TIME_NOTE}{#if rows.some((r) => r.key === "js_inline")}{" "}Here inline scripts have their own row.{/if} What visitors received is under {TERMS.savedByModule}.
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
              {sinceSentence(moduleSince, "web server", sampleAt ?? Date.now(), moduleStarted)}
              {#if moduleSince?.warming}<span class="badge badge-outline-warning" data-testid="warming-pill">{TERMS.tooEarly}</span>{/if}
            </p>
            {#if rows.some((row) => row.regressed)}
              <p class="note" data-testid="savings-module-regression">
                At least one content type came out larger than the original; those bytes
                count as no net savings above.
              </p>
            {/if}
            <table class="data-inline breakdown reads-across phone-grid" data-testid="savings-module-table" aria-label="{TERMS.rewriteTimeSavings}, by type">
              <thead>
                <tr><th scope="col">{COLUMNS.type}</th><th scope="col" class="num">{COLUMNS.original}</th><th scope="col" class="num">{COLUMNS.saved}</th><th scope="col" class="num">{COLUMNS.savedPercent}</th></tr>
              </thead>
              <tbody>
                {#each rows as row (row.key)}
                  <tr>
                    <th scope="row">{row.label}</th>
                    <td class="num">{formatBytes(row.original)}</td>
                    <td class="num">{formatBytes(row.saved)}{#if row.regressed} <span class="note">(no net savings)</span>{/if}</td>
                    <td class="num">{formatPercent(row.percent, row.saved)}</td>
                  </tr>
                {/each}
              </tbody>
            </table>
          {/if}
        {/if}
      </section>

      {#if daemonView?.daemon === "ok" && !daemonView.daemonStatsUnsupported && serveView?.total}
        <section class="counted-part" data-testid="savings-optimizer-served" aria-labelledby="savings-served-heading">
          <h3 class="minor-title" id="savings-served-heading">
            What the optimizer served, by type (since the {optimizerClock.event} started) <ScopeChip label="whole server" shown={optimizerChip} />
          </h3>
          <p class="note" data-testid="savings-qualifier">{SAVINGS_QUALIFIER}</p>
          <div class="split-types">
            {#each split as s (s.key)}
              <div class="split" data-testid="savings-split-{s.key}">
                <h4 class="minor-title">{s.label}</h4>
                {#if s.hasData}
                  <!-- A bar of one share says nothing a sentence does not: drawn from two shares up. -->
                  {#if s.segments.filter((seg) => seg.count > 0).length > 1}
                    <div
                      class="split-bar"
                      role="img"
                      aria-label="{s.label}: {s.segments
                        .filter((seg) => seg.count > 0)
                        .map((seg) => `${seg.label} ${formatCount(seg.count)}`)
                        .join(', ')}"
                    >
                      {#each s.segments as seg (seg.key)}
                        {#if seg.count > 0}
                          <span class="bar-fill {SPLIT_PART[seg.key]}" style:flex-grow={seg.count}></span>
                        {/if}
                      {/each}
                    </div>
                  {/if}
                  {#if s.summary}
                    <p class="split-summary num" data-testid="savings-split-summary">
                      {splitSummaryText(s.summary, s.bytesBasis)}
                    </p>
                  {/if}
                  <!-- A share that counted nothing is not drawn. -->
                  <dl class="split-figures">
                    {#if s.segments[0].count > 0 || (s.verdict?.count ?? 0) > 0}
                      <div>
                        <dt><span class="split-swatch {SPLIT_PART[s.segments[0].key]}" aria-hidden="true"></span>{s.segments[0].label}</dt>
                        <dd class="num">
                          <span class="split-count">{formatCountOf(s.segments[0].count, "request", "requests")}</span>{#if s.verdict}{" · "}{formatCount(
                              s.verdict.count,
                            )}
                            {s.verdict.count === 1 ? "resource" : "resources"}, {formatBytes(s.verdict.bytes)} original{/if}
                        </dd>
                      </div>
                    {/if}
                    {#if s.segments[1].count > 0}
                      <div>
                        <dt><span class="split-swatch {SPLIT_PART[s.segments[1].key]}" aria-hidden="true"></span>{s.segments[1].label}</dt>
                        <dd class="num">
                          <span class="split-count">{formatCountOf(s.segments[1].count, "request", "requests")}</span>
                        </dd>
                      </div>
                    {/if}
                    {#if s.segments[2].count > 0}
                      <div>
                        <dt><span class="split-swatch {SPLIT_PART[s.segments[2].key]}" aria-hidden="true"></span>{s.segments[2].label}</dt>
                        <dd class="num">
                          <span class="split-count">{formatCountOf(s.segments[2].count, "request", "requests")}</span>{#if s.segments[2].bytes > 0}{" · "}{formatBytes(
                              s.segments[2].bytes,
                            )} sent{/if}
                        </dd>
                      </div>
                    {/if}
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
          {#if notServed}
            <p class="note" data-testid="savings-optimizer-not-served">
              {notServed.text}{#if notServed.htmlCacheLink}{" "}<a href="#/html-cache">HTML cache page</a>.{/if}
            </p>
          {/if}
        </section>
      {/if}

      {#if hitRate && hitRate.mode === "optimizable" && (hitRate.excluded ?? 0) > 0}
        <section class="counted-part" data-testid="savings-counting-notes" aria-labelledby="savings-notes-heading">
          <h3 class="minor-title" id="savings-notes-heading">Counting notes</h3>
          <p
            class="note"
            data-testid="savings-not-optimizable"
            title="Fonts, icons and other types the optimizer does not rewrite, responses it does not record (compressed by the origin, not storable, oversized), and requests whose type was never learned"
          >
            +{formatCount(hitRate.excluded)} requests not optimizable or not recorded
          </p>
        </section>
      {/if}
    </details>
  {/if}
</div>

{#snippet byHostSection()}
  <section class="savings-section" data-testid="savings-by-host-section" aria-labelledby="savings-by-host-section-heading">
    <h2 class="section-title" id="savings-by-host-section-heading">By host</h2>
    {#if hostFiguresShown}
      <div class="card host-figures" data-testid={lensHost !== null ? "savings-lens-host" : "savings-this-host"}>
        {#if byHost === null}
          <p class="note" data-testid="savings-host-unsupported">This optimizer version does not report savings per host.</p>
        {:else if focusRow === null}
          <p class="note" data-testid="savings-host-none">No responses counted for {focusHost} since the {optimizerClock.event} started.</p>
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
          <p class="since">{sinceSentence(optimizerSince, optimizerClock.event, sampleAt ?? Date.now())}</p>
        {/if}
      </div>
    {/if}
    {#if hostTable}
      <section class="card reads-across-container" data-testid="savings-by-host-card" data-window={optimizerWindow} data-source="optimizer" aria-labelledby="savings-by-host-heading">
        <h3 class="card-title" id="savings-by-host-heading">{TERMS.countedByOptimizer}, by host</h3>
        <!-- A table that may scroll sideways is a named region that takes keyboard focus (WCAG 2.1.1). -->
        <!-- svelte-ignore a11y_no_noninteractive_tabindex -->
        <div class="table-scroll" role="region" aria-label="Savings by host" tabindex="0">
          <table class="data-inline breakdown reads-across card-table" data-testid="savings-by-host" aria-labelledby="savings-by-host-heading">
            <thead>
              <tr><th scope="col">Host</th><th scope="col" class="num">{COLUMNS.responses}</th><th scope="col" class="num">{COLUMNS.original}</th><th scope="col" class="num">{COLUMNS.saved}</th><th scope="col" class="num">{COLUMNS.savedPercent}</th></tr>
            </thead>
            <tbody>
              {#each hostTable.hosts as row (row.host)}
                <tr>
                  <th scope="row" class="host-cell" data-label="Host">
                    {#if scope.isGlobal}
                      <!-- A host's row sets the host filter to it. -->
                      <a href={withLens(router.hash, row.host)} aria-label="Show only {row.host}" data-testid="savings-host-filter"
                        >{#each nameSegments(row.host) as part, i (i)}{part}<wbr />{/each}</a
                      >
                    {:else}
                      {#each nameSegments(row.host) as part, i (i)}{part}<wbr />{/each}
                    {/if}
                  </th>
                  <td class="num" data-label={COLUMNS.responses}>{formatCount(row.hits)}</td>
                  <td class="num" data-label={COLUMNS.original}>{formatBytes(row.original)}</td>
                  <td class="num" data-label={COLUMNS.saved}>{formatSignedBytes(row.saved)}</td>
                  <td class="num" data-label={COLUMNS.savedPercent}>{formatPercent(row.percent, row.saved)}</td>
                </tr>
              {/each}
              {#if hostTable.other}
                <tr data-testid="savings-by-host-other">
                  <th scope="row" class="host-cell" data-label="Host">Other hosts and responses without a host</th>
                  <td class="num" data-label={COLUMNS.responses}>{formatCount(hostTable.other.hits)}</td>
                  <td class="num" data-label={COLUMNS.original}>{formatBytes(hostTable.other.original)}</td>
                  <td class="num" data-label={COLUMNS.saved}>{formatSignedBytes(hostTable.other.saved)}</td>
                  <td class="num" data-label={COLUMNS.savedPercent}>{formatPercent(hostTable.other.percent, hostTable.other.saved)}</td>
                </tr>
              {/if}
            </tbody>
          </table>
        </div>
        {#if scope.isGlobal}
          <p class="note" data-testid="savings-host-filter-note">Choose a host to show only its figures: it sets the host filter.</p>
        {/if}
        <p class="note">{SAVINGS_QUALIFIER}</p>
        <p class="since" data-testid="since-by-host" title={optimizerSince?.iso ?? undefined}>
          {sinceSentence(optimizerSince, optimizerClock.event, sampleAt ?? Date.now())}
          {#if optimizerSince?.warming}<span class="badge badge-outline-warning" data-testid="warming-pill">{TERMS.tooEarly}</span>{/if}
        </p>
      </section>
    {/if}
  </section>
{/snippet}

<style>
  /* Full-width rows, top to bottom, in the order of the reader's questions. */
  .savings-section {
    display: grid;
    gap: var(--ps-space-md);
    margin-bottom: var(--ps-space-md);
  }
  .whole-server-head {
    margin: var(--ps-space-lg) 0 var(--ps-space-sm);
  }
  /* This card stands on its own between two sections. */
  #savings-holding-back {
    margin-top: var(--ps-space-md);
  }
  /* A card's title on the left, the window its figures cover on the right. */
  .card-head {
    display: flex;
    flex-wrap: wrap;
    align-items: baseline;
    justify-content: space-between;
    gap: 0 var(--ps-space-md);
  }
  .window-line {
    margin: 0;
  }
  .lead-line {
    margin: var(--ps-space-xs) 0 var(--ps-space-sm);
  }
  .definition {
    margin: var(--ps-space-xs) 0 0;
  }
  .total-row {
    font-weight: 600;
  }
  .files-bar {
    margin-top: var(--ps-space-sm);
  }
  .classes {
    margin-top: var(--ps-space-md);
  }
  .breakdown .wrap-cell {
    white-space: normal;
  }
  .counted {
    margin-top: var(--ps-space-md);
  }
  .counted summary {
    cursor: pointer;
  }
  .counted-title {
    display: inline;
  }
  .counted-part {
    margin-top: var(--ps-space-md);
  }
  .chart-card {
    margin-bottom: var(--ps-space-md);
    overflow: hidden;
  }
  /* The ledger: a row's basis and window under its name; the optimizer's parts indented under its row. */
  .ledger-name {
    font-weight: 600;
  }
  .ledger-basis {
    display: block;
    font-weight: 400;
    font-size: var(--ps-font-size-xs);
    color: var(--ps-text-secondary);
  }
  /* The source column carries the row's words: it takes the room, the four figures keep theirs. */
  .ledger th[scope="row"] {
    min-width: min(20rem, 45vw);
  }
  .ledger .part-row th {
    padding-left: var(--ps-space-lg);
    font-weight: 400;
  }
  .ledger-card .card-head {
    margin-bottom: var(--ps-space-sm);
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
  /* Each series' average rate over the range, as a figure beside its name. */
  .legend-key-label {
    color: var(--ps-text-secondary);
  }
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

  .legend-item {
    display: inline-flex;
    align-items: center;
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

  /* On a phone the ledger and the by-host table are label/value cards
     (theme .card-table): no column is cut off. A part row keeps its one figure. */
  @media (max-width: 640px) {
    .ledger td:empty {
      display: none;
    }
    /* The source is the card's title, in lines of its own: no label, and not in columns beside each other. */
    .ledger tbody th[scope="row"] {
      display: block;
    }
    .ledger tbody th[scope="row"]::before,
    .ledger td.wrap-cell::before {
      content: none;
    }
  }
</style>

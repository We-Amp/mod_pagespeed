<!--
  SPDX-License-Identifier: Apache-2.0
  Copyright (c) 2024-2026 We-Amp B.V.
-->

<script module lang="ts">
  import { serveClock, startedWord } from "$lib/utils/since";
  import { leadSavings } from "$lib/utils/serve-savings";
  import { SPLIT_TEXT } from "$lib/data/split-text";
  import { OVERVIEW_SAMPLE_MS, RATE_ALERT_HOLD_MS } from "$lib/alerts";
</script>

<script lang="ts">
  import { wholeServerReach } from "$lib/whole-server-reach.svelte";
  import { openHref } from "$lib/utils/whole-server-reach";
  // Overview: the console's landing page -- is the module working, is the
  // optimizer daemon healthy, and what have they saved. It answers first:
  // one sentence with the state and the figures behind it, then a row of
  // tiles with the headline figures, then the findings and the breakdown by
  // type. One poll samples the module statistics and the daemon's health and
  // statistics together.
  import { usePolling } from "$lib/api/polling.svelte";
  import { isConnectionFailure } from "$lib/api/connection";
  import { ApiError, isUnavailable } from "$lib/api/client";
  import UnavailableCard from "$lib/UnavailableCard.svelte";
  import type { StatsResponse } from "$lib/api/types";
  import { GONE_LOG_HREF, healthSummary, needsAction, num, type AlertSnapshot } from "$lib/alerts";
  import EmptyState from "$lib/EmptyState.svelte";
  import LoadError from "$lib/LoadError.svelte";
  import FindingsPanel from "$lib/FindingsPanel.svelte";
  import { FINDINGS_COVER_TEXT } from "$lib/utils/findings";
  import { liveTailVars, withLiveSample } from "$lib/utils/delivered";
  import { mostlyOf, mostlyText } from "$lib/utils/module-host-savings";
  import { recentLine, recentPeriods } from "$lib/utils/ledger";
  import { cacheHeadlineWindow, headlineWindow, loggedDay, LAST_DAY_WINDOW, pagesProcessed } from "$lib/utils/headline-window";
  import { cacheWindowTile, moduleWindowTile } from "$lib/utils/showcase";
  import { HostSplitState, RecentLogState } from "$lib/recent-reads.svelte";
  import InspectUrlForm from "$lib/InspectUrlForm.svelte";
  import CopyText from "$lib/CopyText.svelte";
  import CopyButton from "$lib/CopyButton.svelte";
  import { parseConfigText } from "$lib/utils/config-text";
  import PageHeader from "$lib/PageHeader.svelte";
  import PublicIntro from "$lib/PublicIntro.svelte";
  import { router } from "$lib/router.svelte";
  import { introFacts, introHidden } from "$lib/utils/public-intro";
  import RefreshNotice from "$lib/RefreshNotice.svelte";
  import ScopeChip from "$lib/ScopeChip.svelte";
  import { formatBytes, formatCount, formatPercent, formatShare, formatSignedBytes } from "$lib/utils/format";
  import StatTile from "$lib/StatTile.svelte";
  import { heldBackBy, holdingBack, NOT_OPTIMIZED, reasonHref, TUNING } from "$lib/utils/not-optimized";
  import { deliveredFamily, smallerByText } from "$lib/utils/delivered";
  import { moduleSavingsByType, optimizedCopyHitRate, perViewRowKey, servedOptimizedText } from "$lib/utils/savings";
  import { shareOf } from "$lib/utils/savings-cards";
  import { capitalize, COLUMNS, COLUMNS_SHORT, PER_VIEW_NOTE, TERMS, UNUSABLE_RESOURCES } from "$lib/data/terms";
  import {
    AGENT_TRAFFIC_NOTE,
    agentLookupLine,
    agentTrafficView,
    signatureNote,
    signaturesChecked,
  } from "$lib/utils/agent-traffic";
  import { SIGNERS_TEXT } from "$lib/utils/web-bot-auth-signers";
  import { uptimeText } from "$lib/utils/since";
  import { consoleHostName, hostSavingsView, siteRow } from "$lib/utils/host-savings";
  import { globalConsoleHref } from "$lib/utils/urls-api";
  import { moduleCountsWholeServer, scopeChipShown } from "$lib/utils/scope-chip";
  import { htmlCacheMode } from "$lib/utils/html-cache";
  import { activeLensHost } from "$lib/host-lens.svelte";
  import { useConsole } from "$lib/api/context";
  import { lastVisitKey, type SinceLastVisit } from "$lib/utils/last-visit";
  import {
    availabilityText,
    countText,
    daemonServeSavings,
    MIN_OPTIMIZER_VERSION,
    moduleSummary,
    unusableResourcesText,
    findingsMark,
    htmlCacheLine,
    minorCacheFigure,
    optimizerStateOf,
    optimizerServes,
    optimizerStateText,
    OPTIMIZER_SETUP_DOC,
    overviewScopeLine,
    overviewVerdict,
    responseHeaderCheck,
    setupChecklist,
    soFarText,
    SETUP_MARK,
    deliveredRatio,
    deliveredTileText,
    notIncludedIn,
    servedBaseText,
    servedRatio,
    serveShareJudgement,
    timeBase,
    verdictLevel,
    type TimeBase,
    sampleOverview,
    toSnapshot,
    variablesOf,
  } from "$lib/utils/overview";

  const { api, scope, lens, findings: findingsService } = useConsole();
  // The findings are the shell's (findings.svelte.ts): this page's poll is
  // their poll while it is open, and their history outlives the page.
  const visit = findingsService.visit;
  const moduleVersion = import.meta.env.VITE_APP_VERSION ?? "dev";

  // Latest good module statistics and latest settled optimizer view, so one
  // failed or busy refresh does not blank what the page already shows.
  let lastModule = $state<StatsResponse | null>(null);
  let daemonView = $state<AlertSnapshot | null>(null);
  let updatedAt = $state<number | null>(null);
  // When the server last answered the module read at all (an error answer
  // counts): the stamp is the age of the figures, this is the age of contact.
  let lastAnswerAt = $state<number | null>(null);

  let alerts = $derived(findingsService.alerts);
  let acknowledged = $derived(findingsService.acknowledged);
  // Read once at mount: the address that brought the reader here named no page.
  let unknownAddress = $state(router.unknownAddress);
  // The public intro says what the "public by configuration" note says, so
  // the note waits while the intro is shown (and the viewer has not hidden it).
  let introDismissed = $state(introHidden(api.basePath));
  let shownAlerts = $derived(
    scope.publicByConfig && !introDismissed ? alerts.filter((a) => a.id !== "admin-public") : alerts,
  );
  // The last sample's message-log read failed (404, 5xx, junk): the summary
  // must then say the findings are unavailable, never "No findings";
  // logOff: because the server has turned the message log off.
  let logUnavailable = $derived(findingsService.logUnavailable);
  let logOff = $derived(findingsService.logOff);

  // The last day, from the statistics log (it counts across
  // restarts): read inside the poll when the page opens and then at most
  // every 15 minutes, the last 7 days only, in 10-minute steps, so the
  // landing page adds one small read of the log. Off, no endpoint, busy or
  // failed: nothing is said here (Savings says how to get a history).
  const logState = new RecentLogState((range, names) => api.getGraphs(range, names));
  const hostSplit = new HostSplitState(() => api.getSavingsByHost());

  // Per-sample bookkeeping runs inside the fetcher, not in an $effect: the
  // fetcher is called from the poll timer (or the Refresh button), outside any
  // reactive context, so these writes cannot re-arm the poll. A transient
  // optimizer read re-uses the previous view's block (toSnapshot's
  // carry-forward), so a 429 from another tab neither blanks the figures nor
  // clears a firing alert. The sample is always booked first (the last good
  // view stays, the alert rules see a transient sample); the fetcher then
  // throws exactly when the module read itself lost the connection --
  // isConnectionFailure covers no answer at all and a gateway's 502/503/504
  // in front of the module -- so the poller counts a failure and backs off
  // the same way every single-leaf page does.
  // The breaker is read beside the sample; on the first one it waits for the
  // configuration's answer within the sample, so the first verdict has it.
  function sampleWithBreaker() {
    const sampling = sampleOverview(api);
    return Promise.all([sampling, findingsService.readBreaker(api, sampling)]);
  }
  const poll = usePolling(
    () =>
      sampleWithBreaker().then(([sample, breaker]) => {
        const snap = findingsService.record(sample, moduleVersion, RATE_ALERT_HOLD_MS, daemonView, breaker);
        // The stamp is the age of the module figures: a sample whose module
        // read failed does not move it.
        if (sample.module.ok) {
          lastModule = sample.module.data;
          updatedAt = sample.at;
          if (visit.begin()) settleVisit(sample.at, sample.module.data, snap);
          // Not awaited: the recent-period line must not hold up the figures.
          logState.read();
          // The module's saving by host, whole-server console only, at most one read a minute.
          if (scope.isGlobal) hostSplit.read(moduleSummary(variablesOf(sample.module.data)).delivered);
        }
        if (snap.daemon !== "transient" || daemonView === null) daemonView = snap;
        // The hosts the optimizer served feed the lens (the best-ranked source).
        lens.observe(hostSavingsView(snap.daemonStats?.serve_savings_by_host)?.hosts.map((r) => r.host) ?? []);
        if (!sample.module.ok) {
          const status = sample.module.error instanceof ApiError ? sample.module.error.status : null;
          if (isConnectionFailure("/stats_json", status)) throw sample.module.error;
        }
        lastAnswerAt = sample.at;
        return sample;
      }),
    OVERVIEW_SAMPLE_MS,
  );

  // What changed since this browser's last visit: settled from this page
  // open's first good answer, once a configuration read has answered (the
  // scope in the key and the digest are then the server's; while it has not,
  // nothing is compared or stored). What this answer lacks is stored as
  // unknown. A page mounted before the comparison is settled shows it when it is.
  let sinceVisit = $state<SinceLastVisit | null>(visit.result);
  void visit.settled.then((line) => {
    sinceVisit = line;
  });
  function settleVisit(at: number, data: StatsResponse, snap: AlertSnapshot): void {
    const moduleStart = num(variablesOf(data), "process_start_ms") ?? null;
    const daemonOk = snap.daemon === "ok";
    const optimizerStart = daemonOk ? (num(snap.daemonStats ?? null, "started_at_ms") ?? null) : null;
    const version = daemonOk ? snap.health?.version : undefined;
    void scope.configRead.then(() => {
      const key = lastVisitKey(window.location.origin, api.basePath, scope.isGlobal, scope.host);
      visit.settle(key, {
        at,
        module: moduleVersion,
        moduleStart,
        serverStart: num(variablesOf(data), "server_start_ms") || null,
        optimizer: typeof version === "string" && version !== "" ? version : null,
        optimizerStart,
        config: scope.configDigest,
      });
    });
  }

  function toggleAutoRefresh() {
    if (poll.autoRefresh) poll.stop();
    else poll.start();
  }

  const acknowledge = (id: string): void => findingsService.acknowledge(id);
  const unacknowledge = (id: string): void => findingsService.unacknowledge(id);

  // The poll fails exactly when the module read lost the connection (see the
  // fetcher above). What this page last read then says nothing about now:
  // the health line and the optimizer's dot claim nothing until an answer.
  let serverDown = $derived(poll.error !== null);
  let moduleError = $derived.by(() => {
    if (poll.error) return poll.error;
    const m = poll.data?.module;
    return m && !m.ok ? m.error : null;
  });
  let vars = $derived(lastModule ? variablesOf(lastModule) : null);
  let summary = $derived(vars ? moduleSummary(vars) : null);
  let unusable = $derived(
    summary === null ? { scale: null, remembered: null, network: null, notFound: null } : unusableResourcesText(summary),
  );
  let cacheRate = $derived(vars ? optimizedCopyHitRate(vars) : null);
  // Each card states its own time base (a start of 0 or less is unknown).
  let sampleAt = $derived(poll.data?.at ?? null);
  // The live counters end the log, so the periods run up to the newest sample.
  let recentAt = $derived(Math.max(logState.readAt, sampleAt ?? 0));
  // A console's log is of the same scope as its counters, on a per-host console too (liveTailVars).
  let recentLog = $derived(withLiveSample(logState.view, liveTailVars(logState.view, vars, scope.isGlobal), sampleAt));
  let recent = $derived(logState.readAt > 0 ? recentPeriods(recentLog, recentAt) : null);
  let moduleStart = $derived.by(() => {
    const v = vars === null ? undefined : num(vars, "process_start_ms");
    return v !== undefined && v > 0 ? v : null;
  });
  let moduleStarted = $derived(startedWord(vars));
  // The optimizer's figures on this page are its serve counters.
  let optimizerClock = $derived(serveClock(daemonView?.daemonStats));
  // One wording for a time base, in the sentence and in the tiles (overview.ts).
  let moduleBase = $derived(timeBase("module", moduleStart, sampleAt ?? 0, moduleStarted));
  let optimizerBase = $derived(timeBase(optimizerClock.event, optimizerClock.startMs, sampleAt ?? 0));
  // A server that keeps no per-host statistics gives a host's console the whole server's counters.
  let moduleWholeServer = $derived(moduleCountsWholeServer(scope.isGlobal, scope.config?.perHostStatistics));
  let moduleScopeLabel = $derived<"this host" | "whole server">(moduleWholeServer ? "whole server" : "this host");
  // Neither card follows the host lens: the module's figures cover the
  // console's scope, the optimizer's the whole server.
  let lensActive = $derived(activeLensHost(scope, lens) !== null);
  // The split is since the start, as the tile is: the sentence names the host only in that window.
  // Kept under a host filter: the tile's figure is the whole server's there too.
  let moduleMostlyHost = $derived(scope.isGlobal ? mostlyOf(hostSplit.split, summary?.delivered ?? null) : null);
  let moduleMostly = $derived(mostlyText(moduleMostlyHost));
  let moduleChip = $derived(scopeChipShown(moduleWholeServer, scope.isGlobal, lensActive));
  let optimizerChip = $derived(scopeChipShown(true, scope.isGlobal, lensActive));
  let wholeServerHref = $derived(openHref(globalConsoleHref(api.basePath, "#/savings"), wholeServerReach.state));
  let scopeLine = $derived(overviewScopeLine(scope.isGlobal, scope.config));
  let optimizer = $derived(daemonView?.daemon === "ok" ? optimizerStateText(daemonView.health) : null);
  let availability = $derived(daemonView && daemonView.daemon !== "ok" ? availabilityText(daemonView.daemon) : null);
  let serveSavings = $derived(daemonServeSavings(daemonView?.daemonStats ?? null));
  // What the optimizer's figure leads with: optimization where it splits its savings.
  let serveLead = $derived(leadSavings(serveSavings));
  // A per-host console: what the optimizer's cache served for this site (its per-host figures).
  let siteServes = $derived.by(() => {
    if (scope.isGlobal || daemonView?.daemon !== "ok") return null;
    const view = hostSavingsView(daemonView.daemonStats?.serve_savings_by_host);
    const site = siteRow(view, consoleHostName(scope.host));
    return site.row === null ? null : site.row;
  });
  let serveLeadLabel = $derived(serveLead?.kind === "optimization" ? SPLIT_TEXT.rewriteLabel : TERMS.countedByOptimizer);
  // This sample's module read failed (the server answered, or not at all):
  // the figures on the page, if any, are the last good ones.
  let moduleStale = $derived(moduleError !== null);
  // The findings' count line; it closes the verdict sentence.
  let findings = $derived(healthSummary(shownAlerts, lastModule !== null && !moduleStale, acknowledged, logUnavailable, logOff));
  // A finding that needs action is marked in words next to the count; the
  // strip's own colour stays with the verdict's word.
  let mark = $derived(findingsMark(findings.level, shownAlerts.some(needsAction)));
  // The module's figures by type, and the optimizer's serves by type (whole server).
  let rows = $derived(vars ? moduleSavingsByType(vars) : null);
  // What visitors received, by type: the module's delivered pairs, once one was sent; null otherwise
  // (a module that does not count them keeps the rewrite-time table, named as such).
  let sentRows = $derived.by(() => {
    if (vars === null || summary?.delivered?.counted !== true) return null;
    return deliveredFamily(vars, "module").rows.filter((row) => row.counted);
  });
  // HTML pages by agent class (AgentClassCounters, on by default): null
  // until the first counted page.
  let agentTraffic = $derived(agentTrafficView(vars));
  // What the HTML cache did for agents, and whether any agent can count as signed.
  let agentLookup = $derived(agentLookupLine(vars));
  // The HTML cache in one line under the tiles, from this page's statistics and the configuration it already has.
  let htmlCache = $derived(
    vars === null
      ? null
      : htmlCacheLine({
          vars,
          mode: scope.configText === null ? null : htmlCacheMode({ config: scope.configText }),
          wholeServer: scope.isGlobal,
          since: moduleBase.text,
          // The optimizer and the breaker as the Cache Summary's row reads them, so the line hides where the row says a state.
          optimizer: optimizerStateOf(daemonView?.daemon ?? null),
          breaker: daemonView?.breaker,
        }),
  );
  let agentSignatureNote = $derived(signatureNote(signaturesChecked(scope.configText, vars), scope.isGlobal));
  // The whole-server console leads with the optimizer's transfer savings, in
  // the second tile. A per-host console never states them as this site's:
  // there they stay in the muted whole-server card, and the module's figure leads.
  let optimizerFigures = $derived(scope.isGlobal && daemonView?.daemon === "ok" && serveSavings !== null);
  // The tiles show whenever there is a figure to lead with: module activity,
  // or the optimizer's serves right after a web server restart. Without one
  // (no traffic yet, or no module figures at all) the two cards carry the page.
  let tiles = $derived(summary !== null && (summary.active || optimizerFigures));
  // No traffic in this console's scope: the first-run steps.
  let idle = $derived(summary !== null && !tiles);
  // The first-run check, on this site's own address.
  const headerCheck = responseHeaderCheck(window.location.origin);
  // The first-run checklist, from what this page already read.
  let setup = $derived(
    idle
      ? setupChecklist({
          rewriting: scope.configText === null ? null : parseConfigText(scope.configText).state,
          traffic: false,
          adminExposed: alerts.some((a) => a.id === "admin-exposed"),
          adminPublic: scope.publicByConfig,
          logUnreadable: logOff || logUnavailable,
          optimizer: daemonView?.daemon ?? null,
        })
      : [],
  );
  let optimizerConfigured = $derived(daemonView?.daemon !== "not-configured");
  // The second tile: what responses from the optimizer's cache saved, as the
  // module counts it on the first tile's time base. A module that does not
  // count it falls back to the optimizer's own figure (whole server), or on a
  // per-host console to the optimizer's figure for this site.
  let cacheTile = $derived.by((): "delivered" | "html" | "optimizer" | "site" | null => {
    if (summary === null || !tiles) return null;
    // A per-host console led by the optimizer's figure for the site: that figure takes the tile.
    if (verdict.lead === "site" && siteServes !== null) return "site";
    if (summary.cacheDelivered !== null) {
      // A minor figure stays on Savings; the HTML cache's share takes the tile where there is one. While the
      // sentence leads with the log's last 24 hours, that day's figures decide, as they do for the sentence.
      const minor =
        headWindow.kind === "day"
          ? headWindow.day.cache !== null && minorCacheFigure(headWindow.day.cache, headWindow.day.module)
          : summary.cacheDelivered.counted && minorCacheFigure(summary.cacheDelivered, summary.delivered);
      if (minor) return htmlCache !== null ? "html" : null;
      return summary.cacheDelivered.counted || optimizerConfigured ? "delivered" : null;
    }
    if (optimizerFigures) return "optimizer";
    return siteServes !== null ? "site" : null;
  });
  // The third tile: the share of requests answered with an optimized copy.
  let servedTile = $derived(optimizerConfigured && summary !== null && summary.inPlaceRequests !== 0);
  // The tile whose figure the sentence states first carries the page's one lead figure.
  let leadTile = $derived.by((): "module" | "cache" => {
    if (verdict.lead === "optimizer" && cacheTile === "optimizer") return "cache";
    if (verdict.lead === "site" && cacheTile === "site") return "cache";
    // While the sentence leads with the log's last 24 hours, it states the module's day first.
    if (verdict.lead === "delivered" && summary?.delivered?.counted !== true && headWindow.kind !== "day" && cacheTile === "delivered") return "cache";
    return "module";
  });
  // A per-host console led by the site's figure shows that tile first.
  let siteFirst = $derived(cacheTile === "site" && leadTile === "cache");
  let judgement = $derived(serveShareJudgement(cacheRate, moduleBase.warming));
  // The one reason holding savings back, under the findings while none needs action.
  let holding = $derived(
    vars === null || shownAlerts.some(needsAction) ? null : holdingBack(vars, sampleAt ?? undefined),
  );
  // Failed fetches are counted with the resources not safe to optimize: the tile's "Why" leads there.
  const NOT_SAFE = NOT_OPTIMIZED.find((r) => r.id === "not-safe")!;
  // What holds savings back, named where little was saved.
  let heldBy = $derived.by(() => {
    const held = heldBackBy(vars, sampleAt ?? undefined);
    return held === null ? null : `${held.reason.label} (${formatCount(held.count)})`;
  });
  // The window the sentence's module figure leads with: the log's last 24 hours while the figure since the start is young.
  let headWindow = $derived(headlineWindow(summary?.delivered ?? null, moduleStart, sampleAt ?? 0, loggedDay(recent?.periods), !logState.settled, undefined, pagesProcessed(vars), heldBy));
  // One line of the last day, except where the sentence leads with those hours itself.
  let recentText = $derived(recent !== null && headWindow.kind !== "day" ? recentLine(recent, recentAt) : null);
  // The optimizer's cache's tile by the same rule: the sentence's day, or its own window, never a near-zero figure.
  let cacheWindow = $derived(
    cacheHeadlineWindow(summary?.cacheDelivered ?? null, headWindow, moduleStart, sampleAt ?? 0, recent?.periods, !logState.settled),
  );
  // The verdict reads this sample only: a failed module read states no figure.
  let verdict = $derived(
    overviewVerdict({
      wholeServer: scope.isGlobal,
      at: sampleAt ?? 0,
      down: serverDown,
      lastAnswerAt,
      module: summary !== null && !moduleStale ? { summary, startMs: moduleStart, started: moduleStarted, window: headWindow, cacheWindow, mostly: moduleMostlyHost } : null,
      staleFiguresAt: lastModule !== null ? updatedAt : null,
      optimizer: {
        availability: daemonView?.daemon ?? "transient",
        serves: daemonView?.daemon === "ok" ? optimizerServes(daemonView.daemonStats) : null,
        ...optimizerClock,
        site: siteServes === null ? null : { host: siteServes.host, saved: siteServes.saved, hits: siteServes.hits, original: siteServes.original },
      },
      // Only active findings that need action weigh in; notes never do.
      findings: shownAlerts.filter(needsAction).map((a) => ({
        id: a.id,
        label: a.label,
        severity: a.severity === "error" ? "error" : "warning",
        degraded: a.degraded,
      })),
    }),
  );
  let level = $derived(verdictLevel(verdict.state, verdict.attention ?? null));
  // The verdict of a failed module read already says the statistics could
  // not be read: the findings count would only say it again.
  let findingsSaid = $derived(moduleStale && lastModule !== null && shownAlerts.length === 0);

  // The findings count is a link to the findings, which follow the tiles
  // (two screens down on a phone): it scrolls there and moves focus.
  let findingsEl = $state<HTMLElement | null>(null);
  function showFindings(event: MouseEvent): void {
    event.preventDefault();
    const el = findingsEl;
    if (el === null) return;
    el.scrollIntoView({ block: "start" });
    // The findings take the focus for this jump only: once the focus moves
    // on they are plain content again, so a click on a finding's text (to
    // select it) does not focus them.
    el.tabIndex = -1;
    el.addEventListener("blur", () => el.removeAttribute("tabindex"), { once: true });
    el.focus({ preventScroll: true });
  }
</script>

<div class="page">
  <PageHeader
    title="Overview"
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
  {#if unknownAddress}
    <div class="notice notice-info unknown-address" role="status" data-testid="unknown-address">
      <p>No page at that address. This is the Overview.</p>
      <button type="button" class="btn btn-secondary btn-compact" onclick={() => (unknownAddress = false)}>Dismiss</button>
    </div>
  {/if}
  {#if scope.publicByConfig}
    <!-- A console public by configuration says what a visitor is looking at, first. -->
    <PublicIntro
      facts={introFacts(scope.configText)}
      optimizerConfigured={daemonView !== null && daemonView.daemon !== "not-configured"}
      basePath={api.basePath}
      onhide={() => (introDismissed = true)}
    />
  {/if}
  <p class="note scope-line" data-testid="overview-scope"><CopyText text={scopeLine} /></p>
  {#if poll.loading}
    <p class="loading">Loading overview…</p>
  {:else}
    <!-- The answer first: the state in a word, the figures behind it, the findings' count. -->
    <div
      class="health-strip"
      class:health-strip-ok={level === "ok"}
      class:health-strip-info={level === "info"}
      class:health-strip-warning={level === "warning"}
      class:health-strip-error={level === "error"}
      data-testid="health-strip"
    >
      <div class="verdict" data-testid="health-summary">
        <p class="verdict-text"><span
          class="status-dot"
          class:status-dot-ok={level === "ok"}
          class:status-dot-info={level === "info"}
          class:status-dot-warning={level === "warning"}
          class:status-dot-error={level === "error"}
          data-testid="health-dot"
        ></span><strong class="verdict-word">{verdict.word}</strong>{verdict.text.slice(verdict.word.length)}</p
        >{#if !serverDown && !findingsSaid}{" "}<span class="verdict-findings">{#if mark}<span
                class="level-badge level-badge-{mark.level}"
                data-testid="findings-mark">{mark.word}</span
              >{" "}{/if}<span data-testid="findings-summary" role="status"
              >{#if shownAlerts.length > 0}<a href="#/overview" data-testid="findings-link" onclick={showFindings}>{findings.text}</a
                >{:else}{findings.text}{/if}</span
            >.</span
          >{/if}
      </div>
    </div>
    {#if sinceVisit}
      <p class="note since-visit" data-testid="since-last-visit" title={sinceVisit.iso}>{sinceVisit.text}</p>
    {/if}
    {#if recentText !== null}
      <!-- One line from the statistics log, restarts included; Savings has the week and what the log holds. -->
      <p class="note since-visit recent-periods" data-testid="overview-recent">
        {recentText} <a href="#/savings?window=history" data-testid="overview-recent-link">Recorded history</a>
      </p>
    {/if}
    {#if logOff}
      <UnavailableCard testid="overview-log-unavailable" />
    {/if}

    <!-- A source's time base, in the page's one wording, with its warming mark. -->
    {#snippet since(base: TimeBase, testid: string)}
      <span data-testid={testid} title={base.iso ?? undefined}>{base.text}</span>{#if base.warming}{" "}<span
          class="badge badge-outline-warning"
          data-testid="warming-pill">{TERMS.tooEarly}</span
        >{/if}
    {/snippet}

    <!-- The optimizer's transfer savings: the second tile on the whole-server
         console (the leading figure), the muted whole-server card on a per-host console. -->
    {#snippet optimizerSavings(lead: boolean)}
      {#if serveSavings && serveLead}
        <div data-testid="optimizer-savings">
          {#if serveLead.kind === "optimization"}
            <!-- Optimization leads; compression is its own line, never added into the figure. -->
            <p class={lead ? "stat-tile-value" : "metric-value figure"} data-testid={lead ? "overview-lead-figure" : undefined}>
              {formatSignedBytes(serveLead.optimization)}
            </p>
            <p class={lead ? "stat-tile-context" : "note figure-context"} data-testid="lead-compression">
              {SPLIT_TEXT.encodingLabel}: {formatSignedBytes(serveLead.compression)}
            </p>
            <p class={lead ? "stat-tile-context" : "note figure-context"}>
              {@render since(optimizerBase, "since-optimizer")}
            </p>
          {:else}
            <p class={lead ? "stat-tile-value" : "metric-value figure"} data-testid={lead ? "overview-lead-figure" : undefined}>
              {formatSignedBytes(serveSavings.saved)}
            </p>
            <p class={lead ? "stat-tile-context" : "note figure-context"}>
              {optimizerBase.warming
                ? `saved of ${formatBytes(serveSavings.original)} so far,`
                : `saved, ${formatPercent(serveSavings.percent, serveSavings.saved)} of ${formatBytes(serveSavings.original)}`}
              {@render since(optimizerBase, "since-optimizer")}
            </p>
          {/if}
        </div>
      {/if}
    {/snippet}

    <!-- The optimizer's state, in the optimizer card. The value is the state word
         alone; "last known" is context. -->
    {#snippet optimizerState(valueClass: string, contextClass: string)}
      {#if optimizer && daemonView}
        <div class="state" data-testid="optimizer-state">
          <p class={valueClass}>
            <span
              class="status-dot"
              class:status-dot-ok={optimizer.ok && !serverDown}
              class:status-dot-warning={!optimizer.ok && !serverDown}
            ></span>{optimizer.word}
          </p>
          {#if serverDown}
            <p class={contextClass} data-testid="optimizer-last-known">Last known state</p>
          {/if}
        </div>
        <p class={contextClass}>Up {uptimeText(daemonView.health?.uptime_seconds)}</p>
        {#if optimizer.busy}
          <p class={contextClass} data-testid="optimizer-busy">All optimizer threads busy.</p>
        {/if}
      {:else if availability}
        <div class="state" data-testid="optimizer-state">
          <p class={valueClass}>
            <span
              class="status-dot"
              class:status-dot-warning={!serverDown && (daemonView?.daemon === "unreachable" || daemonView?.daemon === "unsupported")}
            ></span>{availability.word}
          </p>
          {#if serverDown && daemonView?.daemon !== "transient"}
            <p class={contextClass} data-testid="optimizer-last-known">Last known state</p>
          {/if}
        </div>
      {/if}
    {/snippet}

    {#snippet siteTile(site: NonNullable<typeof siteServes>)}
      <!-- A per-host console: what the optimizer's cache served for this site, by the optimizer's own count.
           Its per-host figures do not split compression out, so the label says so. -->
      <section class="card stat-tile" data-testid="tile-cache" aria-labelledby="tile-cache-label">
        <h2 class="stat-tile-label" id="tile-cache-label">{TERMS.countedByOptimizer}</h2>
        <div data-testid="site-optimizer-savings">
          <p class="stat-tile-value" data-testid={leadTile === "cache" ? "overview-lead-figure" : undefined}>{formatBytes(site.saved)}</p>
          <p class="stat-tile-context">
            saved on {formatCount(site.hits)} {site.hits === 1 ? "response" : "responses"} for {site.host}, compression included
          </p>
        </div>
        <a class="stat-tile-link" href="#/savings" data-testid="module-served-link">Savings<span class="visually-hidden">{` (${TERMS.countedByOptimizer})`}</span></a>
      </section>
    {/snippet}

    {#if tiles && summary}
      <!-- Stale figures say so above them, with the reason. While the server
           is down the connection banner and the verdict already say it. -->
      <RefreshNotice error={serverDown ? null : moduleError} {updatedAt} nextAt={poll.nextAt} />
      <div class="stat-tiles" data-testid="overview-tiles">
        {#if siteFirst && siteServes !== null}
          <!-- The figure the sentence leads with comes first, under the same name. -->
          {@render siteTile(siteServes)}
        {/if}
        {#if summary.delivered !== null && headWindow.kind !== "since-start"}
          <!-- A figure since the start that is young or near zero is not the value: the tile follows the
               sentence's window (the log's last 24 hours, reading, too early, not enough traffic yet), as
               the visitor view does, with the figure since the start in the context. -->
          {@const shown = moduleWindowTile(summary.delivered, headWindow, moduleBase.text, moduleBase.warming)}
          <StatTile
            testid="tile-rewriting"
            label={TERMS.savedByModule}
            value={shown.value}
            ratio={headWindow.kind === "day" ? deliveredRatio(headWindow.day.module, LAST_DAY_WINDOW) : null}
            state={shown.state === true}
            lead={leadTile === "module"}
            href="#/savings"
            link="Savings"
          >
            <p class="stat-tile-context" data-testid="module-bytes-saved">{shown.detail}</p>
          </StatTile>
        {:else if summary.delivered !== null}
          <!-- What visitors received from this server's own rewriting: the sizes of the optimized responses sent,
               from the cache as well. Responses answered from the optimizer's cache are the next tile. -->
          {@const shown = deliveredTileText(summary.delivered, moduleBase.warming, "no optimized response sent yet")}
          <StatTile
            testid="tile-rewriting"
            label={TERMS.savedByModule}
            value={shown.value}
            ratio={deliveredRatio(summary.delivered, moduleBase.text)}
            lead={leadTile === "module"}
            href="#/savings"
            link="Savings"
          >
            <p class="stat-tile-context" data-testid="module-bytes-saved">
              {shown.context}{" "}{@render since(moduleBase, "since-module")}
            </p>
            {#if moduleMostly}
              <!-- One host behind most of the figure: named, so one site does not pass for the server. -->
              <p class="stat-tile-context" data-testid="module-mostly-host">{capitalize(moduleMostly)}.</p>
            {/if}
          </StatTile>
        {:else}
          <section class="card stat-tile" data-testid="tile-rewriting" aria-labelledby="tile-rewriting-label">
            <h2 class="stat-tile-label" id="tile-rewriting-label">{TERMS.rewriteTimeSavings}</h2>
            <div data-testid="module-bytes-saved">
              <p class="stat-tile-value" data-testid={leadTile === "module" ? "overview-lead-figure" : undefined}>
                {formatBytes(summary.bytesSaved)}
              </p>
              <p class="stat-tile-context">
                {#if summary.savedPercent !== null && summary.originalBytes !== null}
                  {moduleBase.warming
                    ? `of ${formatBytes(summary.originalBytes)} so far,`
                    : `${formatShare(summary.savedPercent)} of ${formatBytes(summary.originalBytes)}`}
                {/if}
                {@render since(moduleBase, "since-module")}
              </p>
            </div>
            <a class="stat-tile-link" href="#/savings">Savings<span class="visually-hidden">{` (${TERMS.rewriteTimeSavings})`}</span></a>
          </section>
        {/if}

        {#if cacheTile === "delivered" && summary.cacheDelivered !== null && (cacheWindow.kind !== "since-start" || (!summary.cacheDelivered.counted && (summary.servedByOptimizer ?? 0) > 0))}
          <!-- A figure since the start that is young or near zero is not the value: the tile states the log's
               last 24 hours (the sentence's window where it leads with them), reading, too early or not enough
               traffic yet, or that no answer had a size to compare, as the visitor view does. -->
          {@const shown = cacheWindowTile(summary.cacheDelivered, cacheWindow, moduleBase.text, moduleBase.warming, summary.servedByOptimizer ?? 0)}
          <StatTile
            testid="tile-cache"
            label={TERMS.savedByOptimizerCache}
            value={shown.value}
            ratio={cacheWindow.kind === "day" && cacheWindow.day.cache !== null ? deliveredRatio(cacheWindow.day.cache, LAST_DAY_WINDOW) : null}
            state={shown.state === true}
            lead={leadTile === "cache"}
            href="#/savings"
            link="Savings"
            linkTestid="module-served-link"
          >
            <p class="stat-tile-context" data-testid="cache-bytes-saved">{shown.detail}</p>
            <p class="stat-tile-context" data-testid="savings-relation">{notIncludedIn(TERMS.savedByModule)}</p>
          </StatTile>
        {:else if cacheTile === "delivered" && summary.cacheDelivered !== null}
          <!-- Responses answered from the optimizer's cache, counted by the module on the same time base. -->
          {@const shown = deliveredTileText(summary.cacheDelivered, moduleBase.warming, "no response from the optimizer's cache yet")}
          <StatTile
            testid="tile-cache"
            label={TERMS.savedByOptimizerCache}
            value={shown.value}
            ratio={deliveredRatio(summary.cacheDelivered, moduleBase.text)}
            lead={leadTile === "cache"}
            href="#/savings"
            link="Savings"
            linkTestid="module-served-link"
          >
            <p class="stat-tile-context" data-testid="cache-bytes-saved">
              {shown.context}{" "}{@render since(moduleBase, "since-cache")}
            </p>
            <p class="stat-tile-context" data-testid="savings-relation">{notIncludedIn(TERMS.savedByModule)}</p>
          </StatTile>
        {:else if cacheTile === "html" && htmlCache !== null}
          <!-- The optimizer's cache saved little beside the module: the HTML cache's share leads here instead. -->
          <StatTile testid="tile-html-cache" label={htmlCache.name} value={htmlCache.tile.value} href="#/html-cache" link="HTML cache">
            <p class="stat-tile-context" data-testid="tile-html-cache-context">{htmlCache.tile.context}</p>
            {#if htmlCache.tile.base}<p class="stat-tile-context" data-testid="tile-html-cache-base">{htmlCache.tile.base}</p>{/if}
          </StatTile>
        {:else if cacheTile === "optimizer"}
          <!-- A module that does not count delivered sizes: the optimizer's own figure, named as such. -->
          <section class="card stat-tile" data-testid="tile-cache" aria-labelledby="tile-cache-label">
            <h2 class="stat-tile-label" id="tile-cache-label">{serveLeadLabel}</h2>
            {@render optimizerSavings(leadTile === "cache")}
            <p class="stat-tile-context" data-testid="savings-relation">{notIncludedIn(TERMS.rewriteTimeSavings)}</p>
            <a class="stat-tile-link" href="#/savings" data-testid="module-served-link">Savings<span class="visually-hidden">{` (${serveLeadLabel})`}</span></a>
          </section>
        {:else if cacheTile === "site" && siteServes !== null && !siteFirst}
          {@render siteTile(siteServes)}
        {/if}

        {#if servedTile && cacheRate && cacheRate.percent !== null}
          <!-- Optimized copies only: the Cache page's share of files served counts stored originals too. -->
          {@const words = servedOptimizedText(cacheRate.mode)}
          <StatTile
            testid="tile-served"
            label={TERMS.servedOptimized}
            value={moduleBase.warming ? formatCount(cacheRate.served) : shareOf(cacheRate.served, cacheRate.total)}
            ratio={moduleBase.warming ? null : servedRatio(cacheRate, moduleBase.text)}
            href="#/savings"
            link="Savings"
          >
            <div data-testid="served-share" title={words.tooltip}>
              <p class="stat-tile-context">
                {moduleBase.warming ? `of ${formatCount(cacheRate.total)} ${words.of} so far` : `of ${words.of}`}
              </p>
              {#if !moduleBase.warming}
                <p class="stat-tile-context" data-testid="served-base">{servedBaseText(cacheRate)}</p>
              {/if}
            </div>
            {#if judgement}
              <p class="stat-tile-context" data-testid="serve-share-judgement">{judgement}</p>
            {/if}
          </StatTile>
        {/if}

        <section class="card stat-tile" data-testid="tile-fetch-failures" aria-labelledby="tile-failures-label">
          <!-- Fetches that ended without usable content. The remembered answers and the
               network-level failures are each a counter of their own, said apart and
               never added in. -->
          <h2 class="stat-tile-label" id="tile-failures-label">{UNUSABLE_RESOURCES}</h2>
          <p class="stat-tile-value" data-testid="module-fetch-failures">
            {countText(summary.fetchFailures)}{#if unusable.scale}{" "}<span class="stat-tile-scale" data-testid="module-fetch-failures-scale">{unusable.scale}</span>{/if}
          </p>
          {#if unusable.remembered}
            <p class="stat-tile-context" data-testid="module-fetch-failures-remembered">{unusable.remembered}</p>
          {/if}
          {#if unusable.network}
            <p class="stat-tile-context" data-testid="module-fetch-failures-network">{unusable.network}</p>
          {/if}
          {#if unusable.notFound}
            <p class="stat-tile-context" data-testid="module-optimized-not-found">{unusable.notFound}</p>
          {/if}
          <span class="tile-links">
            <a class="stat-tile-link" href="#/logs?source=module&level=warning" data-testid="module-fetch-failures-link"
              >Module log</a
            >{#if unusable.notFound}<a class="stat-tile-link" href={GONE_LOG_HREF} data-testid="module-optimized-not-found-link">Which URLs</a>{/if}{#if (summary.fetchFailures ?? 0) > 0}<a class="stat-tile-link" href={reasonHref(NOT_SAFE)} data-testid="module-fetch-failures-why"
                >Why</a
              >{/if}
          </span>
        </section>
      </div>
      {#if htmlCache && cacheTile !== "html"}
        <p class="note" data-testid="overview-html-cache"><a href="#/html-cache">{htmlCache.name}</a>: {htmlCache.text}</p>
      {/if}
    {/if}

    <div class="findings-anchor" bind:this={findingsEl} data-testid="findings-anchor">
      <FindingsPanel
        findings={shownAlerts}
        {acknowledged}
        onAcknowledge={acknowledge}
        onUnacknowledge={unacknowledge}
        earlier={findingsService.earlier}
        coverNote={findingsService.seeded ? null : FINDINGS_COVER_TEXT}
      />
    </div>
    {#if holding && !serverDown}
      <p class="note holding-back" data-testid="overview-next-step">
        {TUNING.label} {holding.text} <a href={reasonHref(holding.reason)} data-testid="holding-back-link">{TUNING.link}</a>
      </p>
    {/if}

    <div class="cards">
      <section class="card reads-across-container" data-testid="module-card" aria-labelledby="module-heading">
        <h2 class="card-title" id="module-heading">By type <ScopeChip label={moduleScopeLabel} shown={moduleChip} /></h2>
        {#if summary}
          {#if !tiles}
            <RefreshNotice error={serverDown ? null : moduleError} {updatedAt} nextAt={poll.nextAt} />
          {/if}
          {#if summary.active && sentRows !== null}
            <!-- What visitors received, by type: the first tile's figure, on its time base. -->
            <table class="data-inline breakdown reads-across phone-grid" data-testid="module-by-type">
              <caption>{TERMS.savedByModule}, by type, {moduleBase.text}</caption>
              <thead>
                <tr><th scope="col">{COLUMNS.type}</th><th scope="col" class="num">{COLUMNS.original}</th><th scope="col" class="num">{COLUMNS.sent}</th><th scope="col" class="num">{COLUMNS.saved}</th><th scope="col" class="num"><span class="col-long">{COLUMNS.smallerBy}</span><span class="col-short" aria-hidden="true">{COLUMNS_SHORT.percent}</span></th></tr>
              </thead>
              <tbody>
                {#each sentRows as row (row.key)}
                  <tr>
                    <th scope="row">{row.label}</th>
                    <td class="num">{formatBytes(row.original)}</td>
                    <td class="num">{formatBytes(row.sent)}</td>
                    <td class="num">{formatSignedBytes(row.saved)}</td>
                    <td class="num">{#if moduleBase.warming}<span class="so-far">{soFarText(smallerByText(row))}</span>{:else}{smallerByText(row)}{/if}</td>
                  </tr>
                {/each}
              </tbody>
            </table>
          {:else if summary.active && rows}
            <table class="data-inline breakdown reads-across phone-grid" data-testid="module-by-type">
              <caption>{TERMS.rewriteTimeSavings}, by type</caption>
              <thead>
                <tr><th scope="col">{COLUMNS.type}</th><th scope="col" class="num">{COLUMNS.original}</th><th scope="col" class="num">{COLUMNS.saved}</th><th scope="col" class="num"><span class="col-long">{COLUMNS.savedPercent}</span><span class="col-short" aria-hidden="true">{COLUMNS_SHORT.percent}</span></th></tr>
              </thead>
              <tbody>
                {#each rows as row (row.key)}
                  <tr>
                    <th scope="row">{row.label}</th>
                    <td class="num">{formatBytes(row.original)}</td>
                    <td class="num">{formatBytes(row.saved)}{#if row.regressed} <span class="note">(no net savings)</span>{/if}</td>
                    <td class="num">{#if moduleBase.warming}<span class="so-far">{soFarText(formatPercent(row.percent, row.saved))}</span>{:else}{formatPercent(row.percent, row.saved)}{/if}</td>
                  </tr>
                {/each}
              </tbody>
            </table>
            {#if rows.some((row) => row.key === perViewRowKey(rows) && row.saved > 0)}
              <p class="note" data-testid="module-js-per-view">{PER_VIEW_NOTE[perViewRowKey(rows)]}</p>
            {/if}
          {:else if idle}
            <!-- Nothing counted yet: what to do next, in order. -->
            <EmptyState
              testid="overview-empty"
              title="The module is running. Nothing has been optimized yet."
              detail="Once this web server serves pages, this overview shows what the module and the optimizer are doing."
            />
            <ul class="setup-checklist" data-testid="overview-setup">
              {#each setup as check (check.id)}
                <li data-testid="setup-{check.id}" data-state={check.state}>
                  <span class="setup-mark setup-mark-{check.state}" aria-hidden="true">{SETUP_MARK[check.state].glyph}</span>
                  <span class="visually-hidden">{SETUP_MARK[check.state].word}:</span>
                  <span class="setup-label">{check.label}</span>
                  <span class="setup-detail">{check.detail}</span>
                  {#if check.id === "optimizer" && check.state === "optional"}
                    <a href={OPTIMIZER_SETUP_DOC} target="_blank" rel="noopener noreferrer">Set up the optimizer</a>
                  {/if}
                </li>
              {/each}
            </ul>
            <h3 class="minor-title steps-title">Next steps</h3>
            <ol class="next-steps" data-testid="overview-next-steps">
              <li>Load a page of this site in a browser, twice: the first request starts the optimization.</li>
              <li>
                Check the response header. The module adds its own header to the pages it handles:
                <code class="command" data-testid="overview-header-check">{headerCheck}</code>
                <CopyButton text={headerCheck} testid="overview-header-copy" />
              </li>
              <li>Return to this page. Figures appear with the first optimized response.</li>
            </ol>
          {:else}
            <!-- The optimizer has served; the module's own counters started over. -->
            <p class="note" data-testid="module-nothing-yet">The module has rewritten nothing {moduleBase.text}.</p>
          {/if}
        {:else if moduleError}
          <LoadError
            error={moduleError}
            noun="the module statistics"
            onretry={() => poll.refresh()}
            testid="module-error"
          />
        {/if}
        <p class="more"><a href="#/statistics">All statistics</a></p>
      </section>

      {#if agentTraffic}
        <section class="card reads-across-container" data-testid="agent-traffic-card" aria-labelledby="agent-traffic-heading">
          <h2 class="card-title" id="agent-traffic-heading">AI agent traffic <ScopeChip label={moduleScopeLabel} shown={moduleChip} /></h2>
          <table class="data-inline breakdown reads-across phone-grid" data-testid="agent-traffic">
            <caption>{formatCount(agentTraffic.total)} HTML {agentTraffic.total === 1 ? "page" : "pages"} {moduleBase.text}, by client</caption>
            <thead>
              <tr><th scope="col">Client</th><th scope="col" class="num">Pages</th><th scope="col" class="num">Share</th></tr>
            </thead>
            <tbody>
              {#each agentTraffic.rows as row (row.key)}
                <tr data-testid="agent-traffic-{row.key}">
                  <th scope="row">{row.label}</th>
                  <td class="num">{formatCount(row.count)}</td>
                  <td class="num">{formatShare(row.percent)}</td>
                </tr>
              {/each}
            </tbody>
          </table>
          {#if agentLookup}
            <p class="agent-lookup" data-testid="agent-traffic-lookup">{agentLookup}</p>
          {/if}
          {#if agentSignatureNote !== null}
            <p class="note" data-testid="agent-traffic-unsigned">{agentSignatureNote}</p>
          {/if}
          <p class="note" data-testid="agent-traffic-note"><CopyText text={AGENT_TRAFFIC_NOTE} /></p>
          {#if agentTraffic.rows.some((r) => r.key === "signed" && r.count > 0)}
            <p class="more" data-testid="agent-traffic-signers"><a href="#/html-cache">{SIGNERS_TEXT.overviewLink}</a></p>
          {/if}
        </section>
      {/if}

      <section
        class="card reads-across-container"
        class:card-muted={!scope.isGlobal}
        data-testid="optimizer-card"
        aria-labelledby="optimizer-heading"
      >
        <h2 class="card-title" id="optimizer-heading">
          Optimizer
          {#if typeof daemonView?.health?.version === "string" && daemonView.health.version}<span class="version">{daemonView.health.version}</span>{/if}
          <ScopeChip label="whole server" shown={optimizerChip} />
        </h2>
        {#if !scope.isGlobal && optimizer}
          <p class="note" data-testid="optimizer-scope-note">
            The optimizer serves all hosts, so its state is the whole server's. Per-host figures are on the
            {#if wholeServerHref}<a href={wholeServerHref}>whole-server console</a>{:else}whole-server console{/if}.
          </p>
        {/if}
        {@render optimizerState("metric-value figure", "note")}
        {#if optimizer && daemonView}
          <!-- The optimizer's own figures are on Savings, under how the figures are counted. -->
          {#if daemonView.belowFloor}
            <p class="note" data-testid="optimizer-below-floor">
              This optimizer version is older than {MIN_OPTIMIZER_VERSION}, the oldest this console
              supports. Update the optimizer package.
            </p>
          {/if}
          {#if daemonView.daemonStatsUnsupported}
            <p class="note" data-testid="optimizer-outdated">
              This optimizer version does not provide statistics, so its savings and the findings
              that need them are unavailable. Update the optimizer package.
            </p>
          {/if}
        {:else if availability}
          {#if daemonView?.daemon === "unreachable"}
            <EmptyState
              testid="optimizer-empty"
              title={availability.detail}
              detail="Retrying on every refresh."
            />
          {:else}
            <p class="note">{availability.detail}</p>
            {#if daemonView?.daemon === "not-configured"}
              <p class="more">
                <a href={OPTIMIZER_SETUP_DOC} target="_blank" rel="noopener noreferrer" data-testid="add-optimizer"
                  >Set up the optimizer</a
                >
              </p>
            {/if}
          {/if}
        {/if}
        <p class="more"><a href="#/optimizer">Optimizer status</a></p>
      </section>

      <!-- "Why is this URL not optimized?" starts here, on every console, once there is traffic:
           a card beside the others, not a loose line under them. -->
      {#if !idle}
        <div class="card inspect-card" data-testid="inspect-card">
          <InspectUrlForm />
        </div>
      {/if}
    </div>
  {/if}
</div>

<style>

  /* The verdict is one sentence at the reading size; its first word is the
     state. The row spans the strip, so the findings count sits at the strip's
     right edge, on one line; the sentence keeps the reading measure. On a
     narrow screen the count moves under the sentence whole. */
  .verdict {
    display: flex;
    flex-wrap: wrap;
    align-items: baseline;
    column-gap: var(--ps-space-md);
  }

  .verdict-text {
    flex: 1 1 20rem;
    min-width: 0;
    margin: 0;
  }

  .verdict-findings {
    margin-left: auto;
    white-space: nowrap;
  }

  /* On a phone the count is its own line and may wrap: a count with notes
     ("Nothing needs action · 1 note · 1 warning in the last 15 min") is
     wider than the screen. */
  @media (max-width: 600px) {
    .verdict-findings {
      margin-left: 0;
      white-space: normal;
    }
  }

  .verdict-word {
    font-weight: 600;
  }

  /* What changed since the last visit: a line under the verdict, closer to it than to what follows. */
  .since-visit {
    margin-top: calc(-1 * var(--ps-space-sm));
    margin-bottom: var(--ps-space-md);
  }

  /* The findings follow the tiles; the count in the sentence jumps here,
     clear of the top bar. */
  .findings-anchor {
    scroll-margin-top: calc(var(--ps-topbar-height) + var(--ps-space-md));
  }

  /* Focus lands here only from the count's link, by keyboard or pointer:
     the ring shows where the link went. */
  .findings-anchor:focus {
    outline: 2px solid var(--ps-primary);
    outline-offset: 2px;
    border-radius: var(--ps-border-radius-lg);
  }

  /* The state word and, while the server is down, the line that says it is the last known one. */
  .state {
    display: flex;
    flex-direction: column;
    gap: var(--ps-space-xs);
    min-width: 0;
  }

  .state p {
    margin: 0;
  }

  .figure {
    margin: 0;
    overflow-wrap: anywhere;
  }

  .figure-context {
    margin-top: 0;
  }

  .scope-line {
    margin-bottom: var(--ps-space-md);
  }

  .cards {
    display: grid;
    /* The cards share the full width in equal columns; more cards, more
       columns, and a last card is never left alone on a row of its own
       width. A card is never narrower than the table by type needs (five
       columns of figures, also in a wide system font). */
    grid-template-columns: repeat(auto-fit, minmax(min(100%, 30rem), 1fr));
    gap: var(--ps-space-md);
    /* The two cards are of a size: they share one height. */
  }

  /* Inspect a URL as a card: the card spaces it. */
  .inspect-card :global(.inspect) {
    margin: 0;
  }

  /* The last card: where it would sit alone in the left half of a row of
     two (an odd child), it takes the whole row instead. */
  .inspect-card:nth-child(odd) {
    grid-column: 1 / -1;
  }

  /* A tile's links side by side at its foot. */
  .tile-links {
    display: flex;
    flex-wrap: wrap;
    gap: var(--ps-space-md);
    margin-top: auto;
  }

  .holding-back {
    margin-top: 0;
  }

  .version {
    font-family: var(--ps-font-mono);
    font-size: var(--ps-font-size-xs);
    font-weight: 400;
    color: var(--ps-text-secondary);
    overflow-wrap: anywhere;
  }

  .steps-title {
    margin-top: var(--ps-space-md);
  }

  .next-steps {
    max-width: var(--ps-card-max);
    margin: 0;
    padding-left: var(--ps-space-lg);
    font-size: var(--ps-font-size-sm);
  }

  .next-steps li + li {
    margin-top: var(--ps-space-xs);
  }

  /* The first-run checklist: a mark, the check, and its detail in the secondary colour. */
  .setup-checklist {
    list-style: none;
    margin: var(--ps-space-sm) 0 var(--ps-space-md);
    padding: 0;
  }

  .setup-checklist li {
    display: flex;
    flex-wrap: wrap;
    align-items: baseline;
    column-gap: var(--ps-space-sm);
  }

  .setup-checklist li + li {
    margin-top: var(--ps-space-xs);
  }

  .setup-mark {
    display: inline-block;
    width: 1.25em;
    text-align: center;
    font-weight: 600;
  }

  .setup-mark-done {
    color: var(--ps-success-text);
  }

  .setup-mark-warn {
    color: var(--ps-warning-text);
  }

  .setup-mark-todo,
  .setup-mark-unknown,
  .setup-mark-optional {
    color: var(--ps-text-secondary);
  }

  .setup-label {
    font-weight: 600;
  }

  .setup-detail {
    color: var(--ps-text-secondary);
  }

  .agent-lookup {
    margin: var(--ps-space-sm) 0 0;
  }

  /* A percentage from a young clock: shown, greyed, with "so far". */
  .so-far {
    color: var(--ps-text-secondary);
  }

  /* A command to copy: on its own line, wrapping instead of scrolling. */
  .command {
    display: block;
    margin-top: var(--ps-space-xs);
    padding: var(--ps-space-xs) var(--ps-space-sm);
    border: 1px solid var(--ps-border);
    border-radius: var(--ps-border-radius);
    background: var(--ps-bg-secondary);
    font-family: var(--ps-font-mono);
    font-size: var(--ps-font-size-xs);
    overflow-wrap: anywhere;
  }

  .unknown-address {
    display: flex;
    align-items: baseline;
    justify-content: space-between;
    gap: var(--ps-space-md);
    margin-bottom: var(--ps-space-md);
  }

  .unknown-address p {
    margin: 0;
  }
</style>

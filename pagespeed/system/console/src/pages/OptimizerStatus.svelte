<!--
  SPDX-License-Identifier: Apache-2.0
  Copyright (c) 2024-2026 We-Amp B.V.
-->

<script lang="ts">
  // Optimizer status: the optimizer daemon's health, load, cache and work on
  // one page, read through the module's read-only /v1/daemon/ proxy by ONE
  // composite poll (health, statistics, cooldowns; optimizer-status.ts).
  // Each section renders from its own read. An unavailable read (404: this
  // module serves no daemon endpoints; 501: this optimizer lacks the
  // endpoint; 502: unreachable; 503: not configured) is a normal operating
  // state rendered as an explanation, never an error. When no read answers,
  // the page is that one explanation, named by its reason (daemon.ts), and
  // no section is drawn. The retired Daemon
  // Status, Daemon Back-pressure and Daemon Cache pages redirect here with a
  // section= parameter (redirects.ts).
  import { HIDDEN_QUERY_NOTE, hasHiddenQuery, queryValuesHidden } from "$lib/utils/public-reader";
  import { tick } from "svelte";
  import { replaceViewParams } from "$lib/utils/view-address";
  import { usePolling } from "$lib/api/polling.svelte";
  import { useConsole } from "$lib/api/context";
  import { router } from "$lib/router.svelte";
  import EmptyState from "$lib/EmptyState.svelte";
  import LoadError from "$lib/LoadError.svelte";
  import StatTile from "$lib/StatTile.svelte";
  import BytesTable from "$lib/BytesTable.svelte";
  import Tabs from "$lib/Tabs.svelte";
  import PageHeader from "$lib/PageHeader.svelte";
  import RefreshNotice from "$lib/RefreshNotice.svelte";
  import {
    checkLabel,
    checkResult,
    cooldownReasonLabel,
    counterRows,
    daemonUnavailableReason,
    fieldValue,
    isDaemonUnavailable,
    normalizeCooldowns,
    objectEntries,
    onOffText,
    optimizerAbsence,
    optimizerAbsenceText,
  } from "$lib/utils/daemon";
  import { formatBytes, formatCount, formatDuration } from "$lib/utils/format";
  import { foldStatus, optimizerSection, sampleStatus, statusView, type StatusSample } from "$lib/utils/optimizer-status";
  import { SAVINGS_QUALIFIER, notServedNote, serveSavingsView } from "$lib/utils/serve-savings";
  import { optimizerTable, optimizerTotalLine } from "$lib/utils/savings-cards";
  import { serveClock, sinceLabel, sinceSentence, uptimeText } from "$lib/utils/since";
  import { TERMS } from "$lib/data/terms";
  import { reportsHtmlCache } from "$lib/utils/cache-answered";
  import type { StatsResponse } from "$lib/api/types";
  import { hostSavingsView } from "$lib/utils/host-savings";
  import { detailHref, displayUrl, entryKey } from "$lib/utils/urls-api";
  import {
    formatJobMs,
    formatMicros,
    formatsLine,
    healthWord,
    imageJobRows,
    notificationsLine,
    NOTIFICATIONS_HINT,
    sandboxText,
    syscallFilterText,
    workView,
    WORK_HTML_NOTE,
  } from "$lib/utils/optimizer-work";

  const { api, lens } = useConsole();

  // A section= link (the retired pages' redirects, the Savings page's link)
  // brings its section into view once the first answer has rendered, and
  // names its heading for the shell's focus move (data-page-focus).
  const section = optimizerSection(router.params.get("section"));
  // A section this page does not have leaves the address: it opens Status.
  if (router.params.get("section") !== null && section === null) replaceViewParams({ section: null });
  let scrollPending = section !== null;
  // Three views: the optimizer's health and load, its cache, and the work it
  // did, declined and failed at. section=health and section=load open Status
  // at that block; section=cache opens the cache and section=work the work.
  // Choosing a tab writes it to the address in place, so a reload or a
  // copied link opens the same tab.
  type OptimizerTab = "status" | "cache" | "work";
  const OPTIMIZER_TABS: ReadonlyArray<{ id: OptimizerTab; label: string }> = [
    { id: "status", label: "Status" },
    { id: "cache", label: "Optimizer's cache" },
    { id: "work", label: "Work" },
  ];
  let activeTab = $state<OptimizerTab>(section === "cache" || section === "work" ? section : "status");
  function selectTab(id: OptimizerTab): void {
    activeTab = id;
    replaceViewParams({ section: id === "status" ? null : id });
  }

  let updatedAt = $state<number | null>(null);
  // Whether the module reports an HTML cache (a daemon_html_* counter), for the pointer to its
  // page: from the statistics the console's findings read, or once from this page when none is
  // recent. Unknown (no answer) keeps the pointer, as Savings does.
  let htmlCacheReported = $state(true);
  let htmlCacheAsked = false;
  function noteHtmlCache(vars: unknown): void {
    if (vars !== null && typeof vars === "object") htmlCacheReported = reportsHtmlCache(vars as Record<string, unknown>, false);
  }
  function readHtmlCacheReport(): void {
    const hit = api.recentReply<StatsResponse>("/stats_json", 60_000);
    if (hit !== undefined) {
      if ("data" in hit) noteHtmlCache(hit.data?.variables);
      return;
    }
    if (htmlCacheAsked) return;
    htmlCacheAsked = true;
    api.getStats().then((stats) => noteHtmlCache(stats?.variables), () => undefined);
  }
  // The previous folded sample, so a busy read keeps its last answer. Plain
  // bookkeeping inside the fetcher, never reactive.
  let previous: StatusSample | null = null;
  const poll = usePolling(async () => {
    const folded = foldStatus(previous, await sampleStatus(api));
    readHtmlCacheReport();
    previous = folded;
    if (folded.stats.ok) lens.observe(hostSavingsView(folded.stats.data.serve_savings_by_host)?.hosts.map((r) => r.host) ?? []);
    updatedAt = Date.now();
    if (scrollPending) {
      scrollPending = false;
      void scrollToSectionWhenRendered();
    }
    return folded;
  }, 5000);

  // The first answer renders a microtask or two after the fetcher returns;
  // wait across a few ticks (the Logs page's pin uses the same idiom), then
  // bring the section into view.
  async function scrollToSectionWhenRendered(attempts = 3): Promise<void> {
    for (let i = 0; i < attempts && poll.loading; i++) await tick();
    await tick();
    document.getElementById(`optimizer-${section}`)?.scrollIntoView({ block: "start" });
  }

  let view = $derived(statusView(poll.data ?? null));
  let statsUnavailable = $derived(view.statsError !== null && isDaemonUnavailable(view.statsError));
  // No leaf answered and each says "no optimizer here": the one reason the page gives.
  let absence = $derived(view.allUnavailable ? optimizerAbsence(view.healthError, view.statsError) : null);
  let absenceText = $derived(absence === null ? null : optimizerAbsenceText(absence));

  let checks = $derived(objectEntries(view.health?.checks));
  let browser = $derived(view.health?.browser);
  // Most time remaining first — the entries the operator is waiting on.
  let cooldownsHidden = $derived(queryValuesHidden(view.cooldowns));
  let cooldownEntries = $derived(
    [...normalizeCooldowns(view.cooldowns)].sort((a, b) => (b.remaining_seconds ?? 0) - (a.remaining_seconds ?? 0)),
  );
  let savings = $derived(serveSavingsView(view.stats?.serve_savings));
  let notServed = $derived(savings ? notServedNote(savings.notServed, htmlCacheReported) : null);
  let health = $derived(healthWord(view.health?.status, view.health?.ready));
  let healthTone = $derived<"ok" | "warning" | "error" | undefined>(
    health === null ? undefined : health === "Failing" ? "error" : view.health?.ready === false ? "warning" : "ok",
  );
  let sandbox = $derived(sandboxText(view.health?.browser_sandbox));
  let syscallFilter = $derived(syscallFilterText(view.health?.syscall_filter));
  let notifications = $derived(notificationsLine(view.stats));
  let work = $derived(workView(view.stats));
  let formats = $derived(formatsLine(work.formats));
  let imageJobs = $derived(imageJobRows(view.stats));
  let optTable = $derived(optimizerTable(savings));
  let totalLine = $derived(optimizerTotalLine(savings, optTable));
  // The settings-format check, the one the module's own messages depend on.
  let settingsCheck = $derived.by(() => {
    const found = checks.find(([name]) => name === "shared_config_version");
    return found === undefined ? null : checkResult(found[1]);
  });
  // Every figure counted over time on this page counts since the optimizer
  // started, the serve savings excepted; its cards say so and mark it
  // (data-window).
  let optimizerSince = $derived(updatedAt === null ? null : sinceLabel(view.stats?.started_at_ms, updatedAt));
  let optimizerWindow = $derived.by(() => {
    if (updatedAt === null || optimizerSince === null) return null;
    const sentence = sinceSentence(optimizerSince, "optimizer", updatedAt);
    return { sentence, mark: sentence.charAt(0).toLowerCase() + sentence.slice(1) };
  });
  // The serve savings have a window of their own: their counters can outlive the process.
  let serveCounters = $derived(serveClock(view.stats));
  let serveSince = $derived(updatedAt === null ? null : sinceLabel(serveCounters.startMs, updatedAt));
  let serveWindow = $derived(updatedAt === null ? null : sinceSentence(serveSince, serveCounters.event, updatedAt));

  function toggleAutoRefresh() {
    if (poll.autoRefresh) {
      poll.stop();
    } else {
      poll.start();
    }
  }
</script>

<div class="page">
  <PageHeader
    title="Optimizer status"
    subtitle="Health, load, cache and work of the optimizer service."
    {updatedAt}
    refresh={{
      autoRefresh: poll.autoRefresh,
      intervalMs: 5000,
      onToggle: toggleAutoRefresh,
      onRefresh: () => poll.refresh(),
      failedParts: () => [view.healthError, view.statsError],
    }}
  />
  <RefreshNotice error={poll.error} {updatedAt} nextAt={poll.nextAt} />

  {#if absence !== null && absenceText !== null}
    <div data-testid="optimizer-absent" data-reason={absence}>
      <EmptyState
        testid="daemon-unreachable"
        title={absenceText.title}
        detail={absenceText.detail}
        action={absenceText.doc}
      />
    </div>
  {:else}
  <Tabs
    tabs={OPTIMIZER_TABS}
    active={activeTab}
    label="Optimizer status views"
    idPrefix="optimizer"
    panelId="optimizer-panel"
    onselect={(id) => selectTab(id as OptimizerTab)}
  />
  <div class="daemon-sections" role="tabpanel" id="optimizer-panel" aria-labelledby="optimizer-tab-{activeTab}" tabindex="0">
  {#if activeTab === "status"}
  {#if !poll.loading && view.health}
    <div class="stat-tiles optimizer-tiles" data-testid="optimizer-tiles">
      <StatTile testid="tile-optimizer-health" label="Optimizer health" value={health ?? "Unknown"} tone={healthTone} live />
      {#if settingsCheck !== null}
        <StatTile
          testid="tile-settings-format"
          label="Settings format"
          value={settingsCheck.pass === true ? "No difference seen" : settingsCheck.pass === false ? "Not the module's" : settingsCheck.text}
        >
          {#if settingsCheck.pass === false && settingsCheck.text !== "Fail"}
            <!-- The value already says it failed: the optimizer's own words follow, without "Fail:". -->
            <p class="stat-tile-context">{settingsCheck.text.replace(/^Fail: /, "")}</p>
          {/if}
        </StatTile>
      {/if}
      <!-- Work queued or running right now, not a total: can exceed the worker threads. -->
      <StatTile testid="tile-work-in-progress" label="Work queued or running" value={fieldValue(view.health.inflight)} />
    </div>
  {/if}
  <section class="daemon-section" id="optimizer-health" aria-labelledby="optimizer-health-heading">
    <h2 class="section-title" id="optimizer-health-heading" data-page-focus={section === "health" ? "" : undefined}>Health</h2>
    {#if poll.loading}
      <p class="loading">Loading the optimizer's health…</p>
    {:else if view.health}
      <div class="card status-card kv-card">
        <table class="data-inline" data-testid="optimizer-facts" aria-labelledby="optimizer-health-heading">
          <tbody>
            <tr>
              <th scope="row">Version</th>
              <td class="mono-value">{view.health.version ? (view.health.version.startsWith("v") ? view.health.version : `v${view.health.version}`) : "—"}</td>
            </tr>
            <tr>
              <th scope="row">Uptime</th>
              <td class="num">{uptimeText(view.health.uptime_seconds)}</td>
            </tr>
            {#if browser}
              <tr data-testid="browser-analysis-state">
                <th scope="row">Browser analysis</th>
                <td>{onOffText(browser.enabled)}</td>
              </tr>
            {/if}
            {#if sandbox !== null}
              <tr data-testid="browser-sandbox-state">
                <th scope="row">Browser sandbox</th>
                <td>{sandbox}</td>
              </tr>
            {/if}
            {#if syscallFilter !== null}
              <tr data-testid="syscall-filter-state">
                <th scope="row">System call filter</th>
                <td>{syscallFilter}</td>
              </tr>
            {/if}
          </tbody>
        </table>
      </div>

      {#if checks.length > 0}
        <h3 class="card-title">Checks</h3>
        <!-- A table that may scroll sideways is a named region that takes keyboard focus (WCAG 2.1.1). -->
        <!-- svelte-ignore a11y_no_noninteractive_tabindex -->
        <div class="table-frame" role="region" aria-label="Checks" tabindex="0">
          <table class="data">
            <thead>
              <tr>
                <th scope="col">Check</th>
                <th scope="col">Result</th>
              </tr>
            </thead>
            <tbody>
              {#each checks as [name, value] (name)}
                {@const result = checkResult(value)}
                <tr>
                  <th scope="row" title={name}>{checkLabel(name)}</th>
                  <td>
                    <span class="check"><span
                      class="status-dot"
                      class:status-dot-ok={result.pass === true}
                      class:status-dot-error={result.pass === false}
                      aria-hidden="true"
                    ></span>{result.text}</span>
                  </td>
                </tr>
              {/each}
            </tbody>
          </table>
        </div>
      {/if}

      {#if browser?.enabled}
        <h3 class="card-title" id="optimizer-browser-heading">Browser analysis</h3>
        <div class="card kv-card">
          <table class="data-inline" aria-labelledby="optimizer-browser-heading">
            <tbody>
              {#if browser.chrome_running !== undefined}
                <tr>
                  <th scope="row">Browser running</th>
                  <td class="num">{fieldValue(browser.chrome_running)}</td>
                </tr>
              {/if}
              {#if browser.chrome_consecutive_failures !== undefined}
                <tr>
                  <th scope="row">Consecutive failures</th>
                  <td class="num">{fieldValue(browser.chrome_consecutive_failures)}</td>
                </tr>
              {/if}
              {#if typeof browser.chrome_restart_delay_ms === "number" && browser.chrome_restart_delay_ms > 0}
                <tr>
                  <th scope="row">Restart delay</th>
                  <td class="num">{fieldValue(browser.chrome_restart_delay_ms)} ms</td>
                </tr>
              {/if}
            </tbody>
          </table>
        </div>
      {/if}
    {:else if view.healthError && !view.allUnavailable}
      {#if isDaemonUnavailable(view.healthError)}
        <p class="muted" data-testid="health-unavailable">Health is not available: {daemonUnavailableReason(view.healthError)}.</p>
      {:else}
        <LoadError error={view.healthError} noun="the optimizer's health" onretry={() => poll.refresh()} />
      {/if}
    {/if}
  </section>

  <section class="daemon-section" id="optimizer-load" aria-labelledby="optimizer-load-heading">
    <h2 class="section-title" id="optimizer-load-heading" data-page-focus={section === "load" ? "" : undefined}>Load</h2>
    {#if poll.loading}
      <p class="loading">Loading the optimizer's load…</p>
    {:else if view.stats}
      <div class="card kv-card">
        <table class="data-inline" data-testid="optimizer-load" aria-labelledby="optimizer-load-heading">
          <tbody>
            <!-- The work queued or running is the tile above; it can exceed the threads. -->
            <tr>
              <th scope="row">Worker threads</th>
              <td class="num">{fieldValue(view.stats.thread_pool?.size)}</td>
            </tr>
            <tr>
              <th scope="row">Connections</th>
              <td class="num">{fieldValue(view.stats.connections?.active)} of {fieldValue(view.stats.connections?.max)}</td>
            </tr>
          </tbody>
        </table>
      </div>
      {#if notifications !== null}
        <p class="notifications-line" data-testid="notifications-line">{notifications}</p>
        <p class="note">{NOTIFICATIONS_HINT}</p>
      {/if}

    {:else if view.statsError && !view.allUnavailable}
      {#if statsUnavailable}
        <EmptyState
          testid="statistics-unavailable"
          title="Statistics are not available: {daemonUnavailableReason(view.statsError)}."
          detail="The load and cache sections fill in once the optimizer answers this read."
        />
      {:else}
        <LoadError error={view.statsError} noun="the optimizer's statistics" onretry={() => poll.refresh()} />
      {/if}
    {/if}
  </section>

  {:else if activeTab === "work"}
  <section class="daemon-section" id="optimizer-work" aria-labelledby="optimizer-work-heading">
    <h2 class="section-title" id="optimizer-work-heading" data-page-focus={section === "work" ? "" : undefined}>Work</h2>
    {#if poll.loading}
      <p class="loading">Loading the optimizer's statistics…</p>
    {:else if view.stats}
      {#if work.byType.length === 0 && work.declined.length === 0 && work.trouble.length === 0}
        <p class="muted" data-testid="work-absent">This optimizer version does not report its work.</p>
      {/if}
      {#if work.byType.length > 0}
        <h3 class="card-title" id="work-done-heading">Work done</h3>
        <p class="note">Optimized copies the optimizer wrote to its cache since it started. Time spent covers the requests of that type it handled to the end, whether they wrote a copy or not; requests that ended early and warm-ups are not in it. Waiting in the queue is not included.</p>
        <!-- A table that may scroll sideways is a named region that takes keyboard focus (WCAG 2.1.1). -->
        <!-- svelte-ignore a11y_no_noninteractive_tabindex -->
        <div class="table-frame" role="region" aria-label="Work done" tabindex="0" data-window={optimizerWindow?.mark} data-source="optimizer">
          <table class="data" data-testid="work-done" aria-labelledby="work-done-heading">
            <thead>
              <tr>
                <th scope="col">Content</th>
                <th scope="col" class="num">Copies written</th>
                <th scope="col" class="num">Time spent</th>
              </tr>
            </thead>
            <tbody>
              {#each work.byType as row (row.key)}
                <tr>
                  <th scope="row" class="type-cell">{row.label}</th>
                  <td class="num">{formatCount(row.written)}</td>
                  <td class="num">{row.timeUs === null ? "—" : formatMicros(row.timeUs)}</td>
                </tr>
              {/each}
            </tbody>
          </table>
        </div>
        {#if formats !== null}
          <p class="note" data-testid="work-formats">{formats}</p>
        {/if}
        {#if work.byType.some((r) => r.key === "html")}
          <p class="note" data-testid="work-html-note">{WORK_HTML_NOTE}</p>
        {/if}
      {/if}
      {#if imageJobs.length > 0}
        <section
          class="card reads-across-container job-card"
          data-testid="work-image-jobs"
          data-window={optimizerWindow?.mark}
          data-source="optimizer"
          aria-labelledby="work-image-jobs-heading"
        >
          <h3 class="card-title" id="work-image-jobs-heading">Optimizer: time per image job</h3>
          {#if optimizerWindow}<p class="note">{optimizerWindow.sentence}</p>{/if}
          <p class="note">As the optimizer reports them. A percentile is the upper end of its bucket: exact up to 100 ms, at most 10% high above that.</p>
          <!-- svelte-ignore a11y_no_noninteractive_tabindex -->
          <div class="table-frame fit-frame" role="region" aria-label="Time per image job" tabindex="0">
            <table class="data-inline" data-testid="work-image-jobs-table" aria-labelledby="work-image-jobs-heading">
              <thead>
                <tr>
                  <th scope="col">Job</th>
                  <th scope="col" class="num">Jobs</th>
                  <th scope="col" class="num">Average</th>
                  <th scope="col" class="num">Median</th>
                  <th scope="col" class="num">90th percentile</th>
                  <th scope="col" class="num">Longest</th>
                </tr>
              </thead>
              <tbody>
                {#each imageJobs as row (row.key)}
                  <tr data-testid="work-image-jobs-{row.key}">
                    <th scope="row" class="wrap-cell">{row.label}</th>
                    <td class="num">{formatCount(row.jobs)}</td>
                    <td class="num">{row.mean === null ? "—" : formatJobMs(row.mean)}</td>
                    <td class="num">{row.p50 === null ? "—" : formatJobMs(row.p50)}</td>
                    <td class="num">{row.p90 === null ? "—" : formatJobMs(row.p90)}</td>
                    <td class="num">{row.max === null ? "—" : formatJobMs(row.max)}</td>
                  </tr>
                {/each}
              </tbody>
            </table>
          </div>
          <p class="note">One job makes every variant of one image. Waiting in the queue is not included. The 90th percentile is shown from 100 jobs.</p>
        </section>
      {/if}
      {#each [
        { id: "declined", title: "Declined, and why", meaning: "Work the optimizer chose not to keep or not to use. A decline is a decision, not a fault.", rows: work.declined },
        { id: "trouble", title: "Trouble", meaning: "Counted since the optimizer started. A few over a long uptime can be normal; a number that keeps rising is worth a look in the optimizer log.", rows: work.trouble },
      ] as table (table.id)}
        {#if table.rows.length > 0}
          <h3 class="card-title" id="work-{table.id}-heading">{table.title}</h3>
          <p class="note">{table.meaning}</p>
          <!-- svelte-ignore a11y_no_noninteractive_tabindex -->
          <div class="table-frame" role="region" aria-label={table.title} tabindex="0" data-window={optimizerWindow?.mark} data-source="optimizer">
            <table class="data" data-testid="work-{table.id}" aria-labelledby="work-{table.id}-heading">
              <thead>
                <tr>
                  <th scope="col">What</th>
                  <th scope="col" class="num">Count</th>
                </tr>
              </thead>
              <tbody>
                {#each table.rows as row (row.key)}
                  <tr>
                    <th scope="row">{row.label}</th>
                    <td class="num">{formatCount(row.value)}</td>
                  </tr>
                {/each}
              </tbody>
            </table>
          </div>
        {/if}
      {/each}
    {:else if view.statsError && !view.allUnavailable}
      {#if statsUnavailable}
        <EmptyState
          testid="statistics-unavailable"
          title="Statistics are not available: {daemonUnavailableReason(view.statsError)}."
          detail="This view fills in once the optimizer answers this read."
        />
      {:else}
        <LoadError error={view.statsError} noun="the optimizer's statistics" onretry={() => poll.refresh()} />
      {/if}
    {/if}
  </section>
  {:else}
  <section class="daemon-section" id="optimizer-cache" aria-labelledby="optimizer-cache-heading">
    <h2 class="section-title" id="optimizer-cache-heading" data-page-focus={section === "cache" ? "" : undefined}>Optimizer's cache</h2>
    {#if poll.loading}
      <p class="loading">Loading the statistics of the optimizer's cache…</p>
    {:else if view.stats}
      <div class="card kv-card">
        <table class="data-inline" data-testid="optimizer-cache-size" aria-labelledby="optimizer-cache-heading">
          <tbody>
            <tr>
              <th scope="row">Cache entries</th>
              <td class="num">{fieldValue(view.stats.cache?.entries)}</td>
            </tr>
            <tr>
              <th scope="row">Cache size</th>
              <td class="num">{formatBytes(view.stats.cache?.size_bytes)}</td>
            </tr>
          </tbody>
        </table>
      </div>

      <section
        class="card reads-across-container savings-card"
        data-testid="serve-savings-card"
        data-window={serveWindow === null ? undefined : serveWindow.charAt(0).toLowerCase() + serveWindow.slice(1)}
        data-source="optimizer"
        aria-labelledby="serve-savings-heading"
      >
        <h3 class="card-title" id="serve-savings-heading">{TERMS.countedByOptimizer}</h3>
        {#if serveWindow}<p class="note" data-testid="serve-savings-window">{serveWindow}</p>{/if}
        <p class="note" data-testid="serve-savings-source">
          The optimizer's own tally. The module adds to it each time it serves an
          optimized response from the optimizer's cache. {SAVINGS_QUALIFIER}
        </p>
        {#if savings === null}
          <p class="muted" data-testid="serve-savings-absent">This optimizer version does not report what its cache saved.</p>
        {:else}
          {#if optTable !== null}
            {#if totalLine}<p class="note" data-testid="serve-savings-total">{totalLine}</p>{/if}
            <BytesTable table={optTable} testid="serve-savings-table" name={TERMS.countedByOptimizer} warming={serveSince?.warming ?? false} />
            <p class="note">Bars are not on one scale: each is 100% of its own original.</p>
            {#if optTable.coverage}
              <p class="note" data-testid="serve-savings-coverage">{optTable.coverage}</p>
            {/if}
            <p class="note" data-testid="serve-savings-basis">
              Original is the file as the origin has it, uncompressed, so compression counts as saving.
            </p>
          {:else}
            <p class="muted" data-testid="serve-savings-none">
              No optimized responses have been served from the optimizer's cache yet.
            </p>
          {/if}
          {#if notServed}
            <p class="note" data-testid="serve-savings-not-served">{notServed.text}{#if notServed.htmlCacheLink}{" "}<a href="#/html-cache">HTML cache page</a>.{/if}</p>
          {/if}
          <details class="raw" data-testid="serve-savings-raw">
            <summary>Raw counters</summary>
            <table class="data-raw">
              <thead>
                <tr><th scope="col">Counter</th><th scope="col" class="num">Value</th></tr>
              </thead>
              <tbody>
                {#each counterRows(view.stats.serve_savings, "serve_savings") as row (row.name)}
                  <tr><td>{row.name}</td><td class="num">{row.value}</td></tr>
                {/each}
              </tbody>
            </table>
          </details>
        {/if}
      </section>
      <h3 class="card-title">URLs on hold</h3>
      <p class="note">The optimizer holds a URL for a short while: while it works on it, after it could not store the result, or for a few seconds before it looks at a page again, for example while the page's CSS is not yet cached.</p>
      {#if view.cooldowns === null}
        <p class="muted">The on-hold list is not available on this optimizer.</p>
      {:else if cooldownEntries.length === 0}
        <p class="muted">No URLs on hold.</p>
      {:else}
        {#if cooldownsHidden}
          <p class="note" data-testid="on-hold-query-hidden">{HIDDEN_QUERY_NOTE}</p>
        {/if}
        <!-- A table that may scroll sideways is a named region that takes keyboard focus (WCAG 2.1.1). -->
        <!-- svelte-ignore a11y_no_noninteractive_tabindex -->
        <div class="table-frame" role="region" aria-label="URLs on hold" tabindex="0">
          <table class="data">
            <thead>
              <tr>
                <th scope="col">URL</th>
                <th scope="col">Reason</th>
                <th scope="col" class="num">Tried again in</th>
                <th scope="col" class="num">Hold time</th>
              </tr>
            </thead>
            <tbody>
              <!-- Keyed by index: entry.url is optional and untrusted, so
                   duplicate or absent URLs must not throw. -->
              {#each cooldownEntries as entry, i (i)}
                {@const key = cooldownsHidden && hasHiddenQuery(entry.url) ? null : entryKey(entry.url, entry.hostname, entry.scheme)}
                <tr>
                  <th scope="row" class="url-cell">{#if key !== null}<a href={detailHref(key)}>{displayUrl(key)}</a>{:else}{entry.url ?? "—"}{/if}</th>
                  <td>{cooldownReasonLabel(entry.reason) ?? "—"}</td>
                  <td class="num">{formatDuration(entry.remaining_seconds)}</td>
                  <td class="num">{formatDuration(entry.duration_seconds)}</td>
                </tr>
              {/each}
            </tbody>
          </table>
        </div>
      {/if}
    {:else if view.statsError && !view.allUnavailable}
      {#if statsUnavailable}
        <EmptyState
          testid="statistics-unavailable"
          title="Statistics are not available: {daemonUnavailableReason(view.statsError)}."
          detail="The load and cache figures fill in once the optimizer answers this read."
        />
      {:else}
        <LoadError error={view.statsError} noun="the optimizer's statistics" onretry={() => poll.refresh()} />
      {/if}
    {/if}
  </section>
  {/if}
  </div>
  {/if}
</div>

<style>
  .status-card {
    margin-bottom: var(--ps-space-lg);
  }

  /* A card of a few labelled values, and a small table's frame, are as wide
     as what they hold: never a short table in a long empty box. */
  .kv-card,
  .fit-frame {
    width: fit-content;
    min-width: 0;
    max-width: 100%;
  }

  /* The tiles span the row above the sections. */
  .optimizer-tiles {
    grid-column: 1 / -1;
  }

  .savings-card,
  .job-card {
    margin-top: var(--ps-space-md);
  }

  .wrap-cell {
    white-space: normal;
  }

  .notifications-line {
    margin: var(--ps-space-md) 0 0;
  }

  /* One column on a laptop; on a wide window the sections sit side by
     side instead of stretching their figures across the screen. */
  .daemon-sections {
    display: grid;
    grid-template-columns: repeat(auto-fit, minmax(min(100%, var(--ps-card-max)), 1fr));
    align-items: start;
    column-gap: var(--ps-space-xl);
  }

  .daemon-section {
    min-width: 0;
    margin-bottom: var(--ps-space-xl);
    scroll-margin-top: calc(var(--ps-topbar-height) + var(--ps-space-md));
  }

  /* A URL: the mono face of a name an operator would search for. */
  .url-cell {
    font-family: var(--ps-font-mono);
    word-break: break-all;
  }
  /* A type label ("JavaScript") is one word: it never breaks. */
  .type-cell {
    word-break: normal;
    white-space: nowrap;
  }


  .raw {
    margin-top: var(--ps-space-sm);
  }
</style>

<!--
  SPDX-License-Identifier: Apache-2.0
  Copyright (c) 2024-2026 We-Amp B.V.
-->

<script lang="ts">
  import { logEntriesFileName, logEntriesText } from "$lib/utils/share-text";
  import { downloadText } from "$lib/utils/diagnostics";
  import { wholeServerReach } from "$lib/whole-server-reach.svelte";
  import { openHref } from "$lib/utils/whole-server-reach";
  // Logs: the module's message log and the optimizer daemon's log ring on
  // one timeline, newest first (timeline.ts), read by ONE composite poll
  // every 5 seconds: message_history from its cursor (mergeMessages) and
  // the optimizer's ring from its cursor with catch-up reads
  // (readLogPages). Each source fails on its own and says so above the
  // list; the poller sees an error only when the module's log cannot be
  // read and nothing is buffered, or when that read is busy.
  //
  // One view keeps the old Optimizer Logs page exactly: the optimizer only
  // with grouping off (source=optimizer&group=0) is the raw stream -- oldest
  // to newest, following the newest entry until the reader scrolls up, a
  // "Jump to newest" that counts what arrived since, the restart/gap/shed
  // markers inline, and a 3-second poll of the optimizer's ring alone.
  //
  // The view (source, grouping, the text filter `q=`) is preset by the
  // address when the page mounts; the text filter writes itself back, so a
  // link to "the entries that name this URL" can be shared. A URL in an
  // entry links to the URL and, by the mark after it, to its page in this
  // console; the mark is drawn by the stylesheet, so the entry's text stays
  // the log's own (to read, to select and to copy).
  // The Source and Group repeats controls then change it in place:
  // the page stays mounted with its one poller, so the filter text, the
  // levels, the expanded rows, the scroll position and the keyboard focus
  // stay where they are, and the choice is written into the address
  // (view-address.ts). The fetcher reads the view as it is at each poll;
  // entering or leaving the raw view changes the poller's interval.
  //
  // Per-sample bookkeeping (both cursors and buffers) lives INSIDE the
  // fetcher, never in an $effect (polling-discipline.test.ts).
  //
  // The optimizer log is whole-server only: once /config has settled the
  // scope a per-vhost console never asks for it, and a real 403 before that
  // switches it off for this page's lifetime.
  //
  // Both logs carry visitor-controlled bytes (URLs, user agents): text
  // renders as text nodes; only an http(s) URL that parses becomes a link
  // (linkify.ts), the module's messages and the optimizer's lines alike.
  import { tick } from "svelte";
  import { usePolling } from "$lib/api/polling.svelte";
  import { isBusyAnswer } from "$lib/api/poller";
  import { useConsole } from "$lib/api/context";
  import { ApiError, isUnavailable } from "$lib/api/client";
  import { HIDDEN_QUERY_NOTE, queryValuesHidden, HIDDEN_LOG_NOTE, isHiddenFromPublic } from "$lib/utils/public-reader";
  import UnavailableCard from "$lib/UnavailableCard.svelte";
  import { router } from "$lib/router.svelte";
  import { activeLensHost } from "$lib/host-lens.svelte";
  import EmptyState from "$lib/EmptyState.svelte";
  import LoadError from "$lib/LoadError.svelte";
  import PageHeader from "$lib/PageHeader.svelte";
  import RefreshNotice from "$lib/RefreshNotice.svelte";
  import ReadFailure from "$lib/ReadFailure.svelte";
  import { knownPerVhostScope, scopeSettled } from "$lib/utils/config-scope";
  import { PUBLIC_PATHS_NOTE } from "$lib/utils/server-paths";
  import { errorCode, isDaemonUnavailable, optimizerUnavailableNote, wholeServerConsoleOnlyError } from "$lib/utils/daemon";
  import { TERMS } from "$lib/data/terms";
  import { formatCount, formatIsoTitle } from "$lib/utils/format";
  import { linkSegments } from "$lib/utils/linkify";
  import { inspectHrefForLink } from "$lib/utils/url-inspect";
  import { textNamesHost } from "$lib/utils/host-lens";
  import { replaceViewParams } from "$lib/utils/view-address";
  import { settledCount } from "$lib/utils/filter-status";
  import {
    EMPTY_LOG_BUFFER,
    countUnseen,
    displayLogText,
    filterLogRows,
    formatLogTimestamp,
    localZoneText,
    globalConsoleLogsHref,
    readLogPages,
    visibleLogRows,
    type LogBuffer,
  } from "$lib/utils/logs-buffer";
  import { mergeMessages, type MessagesState } from "$lib/utils/message-cursor";
  import { MAX_GROUP_ENTRIES } from "$lib/utils/message-groups";
  import {
    TIMELINE_LEVELS,
    TIMELINE_RENDER_CAP,
    filterEntries,
    groupTimeline,
    isKnownTimelineLevel,
    levelCounts,
    moduleEntries,
    optimizerEntries,
    parseSourceFilter,
    streamNotes,
    timelineLevelFilter,
    type SourceFilter,
  } from "$lib/utils/timeline";

  const { api, scope, lens } = useConsole();

  // Cap on how many module messages are kept client-side across polls.
  const MAX_RETAINED_MESSAGES = 2000;

  const POLL_MS = 5000;
  const RAW_POLL_MS = 3000;

  // The view: preset by the address the page was opened with, then the
  // operator's to change with the controls below. A per-vhost console shows
  // the module's messages only.
  const linkedSource: SourceFilter = scope.isGlobal ? parseSourceFilter(router.params.get("source")) : "module";
  // A source this page does not have leaves the address: it shows both logs.
  const sourceParam = router.params.get("source");
  if (sourceParam !== null && sourceParam !== "module" && sourceParam !== "optimizer") replaceViewParams({ source: null });
  const linkedGrouped = router.params.get("group") !== "0";
  const linkedRaw = linkedSource === "optimizer" && !linkedGrouped;
  let source = $state<SourceFilter>(linkedSource);
  let grouped = $state(linkedGrouped);
  let raw = $derived(source === "optimizer" && !grouped);
  let intervalMs = $derived(raw ? RAW_POLL_MS : POLL_MS);

  // Both buffers are replaced wholesale by each fold, never deep-proxied.
  let messages: MessagesState = $state.raw({ items: [], next: 0 });
  let messageQueriesHidden = $state(false);
  let optimizer: LogBuffer = $state.raw(EMPTY_LOG_BUFFER);
  let moduleError = $state.raw<Error | null>(null);
  let optimizerError = $state.raw<Error | null>(null);
  // A real whole_server_console_only answer: never ask the optimizer again.
  let optimizerOff = $state(false);
  let updatedAt = $state<number | null>(null);

  // The raw view only (the old page's rules): follow pins the list to the
  // newest entry until the reader scrolls up; unfollowed, the render window
  // stays anchored where the reader left it, and the jump button counts
  // what arrived since.
  let follow = $state(true);
  let anchorId: number | null = $state(null);
  let unseenFrom: number | null = $state(null);
  let logEl: HTMLDivElement | undefined = $state();

  function asError(reason: unknown): Error {
    return reason instanceof Error ? reason : new Error(String(reason));
  }

  const poll = usePolling(async () => {
    // The view this read is for: a control may change it before the answer.
    const rawRead = raw;
    const previousNextId = optimizer.nextId;
    // The optimizer's log is whole-server only: the first read of a visit waits for the scope (scopeSettled).
    const askOptimizer = () => !optimizerOff && !knownPerVhostScope(scope.config, scope.isGlobal);
    const [mod, opt] = await Promise.allSettled([
      // The raw view reads the optimizer's ring alone, as the old page did.
      rawRead ? Promise.resolve(null) : api.getMessages(messages.next || undefined),
      scopeSettled(scope).then(() =>
        askOptimizer() ? readLogPages((since) => api.daemonLogs(since), optimizer) : Promise.reject(wholeServerConsoleOnlyError()),
      ),
    ]);
    if (mod.status === "fulfilled") {
      if (mod.value !== null) {
        messageQueriesHidden = queryValuesHidden(mod.value);
        messages = mergeMessages(messages, mod.value, MAX_RETAINED_MESSAGES);
      }
      moduleError = null;
    } else if (!isBusyAnswer(asError(mod.reason))) {
      moduleError = asError(mod.reason);
    }
    if (opt.status === "fulfilled") {
      optimizer = opt.value.state;
      optimizerError = null;
      // Pin after Svelte renders the fold: a fetch-completion DOM write, not
      // an $effect (the old page's rule).
      if (raw && follow) void pinToNewestWhenRendered();
    } else {
      const err = asError(opt.reason);
      if (errorCode(err) === "whole_server_console_only") optimizerOff = true;
      if (!isBusyAnswer(err)) optimizerError = err;
      // The raw view's one source is busy: the poller's one-second retry,
      // with the current view kept.
      if (rawRead && isBusyAnswer(err)) throw err;
    }
    if (mod.status === "rejected") {
      const err = asError(mod.reason);
      // The poller's rules apply to the page's primary source: a busy read
      // retries soon; a failure with nothing at all to show is the page's.
      if (isBusyAnswer(err)) throw err;
      // Turned off on purpose: the page's state, but only when the
      // optimizer log is no help either (the poller then stops for good);
      // otherwise the optimizer's entries keep refreshing.
      const optimizerGone =
        opt.status === "rejected" &&
        (isUnavailable(opt.reason) || isHiddenFromPublic(asError(opt.reason)) || errorCode(asError(opt.reason)) === "whole_server_console_only");
      if (isUnavailable(err)) {
        if (optimizerGone && messages.items.length === 0 && optimizer.rows.length === 0) throw err;
      } else if (messages.items.length === 0 && optimizer.rows.length === 0) throw err;
    }
    updatedAt = Date.now();
    return updatedAt;
  }, linkedRaw ? RAW_POLL_MS : POLL_MS);

  async function pinToNewestWhenRendered(attempts = 3): Promise<void> {
    // On the very first page the list mounts only once the poller's own
    // "loading" flag flips, a later microtask than this fetcher's return:
    // retry across a few ticks (the old page's rule).
    for (let i = 0; i < attempts; i++) {
      await tick();
      if (!follow) return;
      if (logEl) {
        logEl.scrollTop = logEl.scrollHeight;
        return;
      }
    }
  }

  // The level filter is a preset from the link (level=) and the operator's
  // to change from there; a link to the raw view shows every level unless
  // it names one, as the old page did. Changing the view with the controls
  // leaves the levels as the operator set them.
  // A level this page does not have shows every level, and the address says so (level=debug).
  const rawLevel = router.params.get("level");
  const levelParam = rawLevel === null || isKnownTimelineLevel(rawLevel) ? rawLevel : "debug";
  if (levelParam !== rawLevel) replaceViewParams({ level: levelParam });
  const levelKnown = isKnownTimelineLevel(levelParam);
  let enabledLevels = $state(timelineLevelFilter(linkedRaw && levelParam === null ? "debug" : levelParam));
  let text = $state(router.params.get("q") ?? "");
  let expanded = $state<Record<string, boolean>>({});

  let perVhost = $derived(optimizerOff || knownPerVhostScope(scope.config, scope.isGlobal));
  let lensHost = $derived(activeLensHost(scope, lens));
  let allEntries = $derived([...moduleEntries(messages.items), ...optimizerEntries(optimizer.rows)]);
  let sourceEntries = $derived(source === "both" ? allEntries : allEntries.filter((e) => e.source === source));
  // The host filter narrows the whole: the level counts and "of N" count only the entries that name the host.
  let hostEntries = $derived(lensHost === null ? sourceEntries : sourceEntries.filter((e) => textNamesHost(e.text, lensHost!)));
  let counts = $derived(levelCounts(hostEntries));
  let filtered = $derived(filterEntries(allEntries, { source, levels: enabledLevels, text, host: lensHost }));
  let rows = $derived(groupTimeline(filtered, grouped));

  let downloadStatus = $state("");
  function downloadShown() {
    const at = Date.now();
    const text = logEntriesText(filtered, import.meta.env.VITE_APP_VERSION ?? "dev", at);
    downloadStatus = downloadText(text, logEntriesFileName(at)) ? "Downloaded" : "Not downloaded: this browser cannot save the file";
  }
  let visibleRows = $derived(rows.slice(0, TIMELINE_RENDER_CAP));
  let notes = $derived(streamNotes(optimizer.rows));
  let globalHref = $derived(openHref(globalConsoleLogsHref(api.basePath, levelParam), wholeServerReach.state));
  // The raw view's rows: the optimizer's buffer in arrival order, markers kept.
  let rawRows = $derived(
    filterLogRows(optimizer.rows, enabledLevels, text).filter(
      // Markers stay (they say where the stream broke); entries must name the lens host.
      (row) => lensHost === null || row.kind !== "entry" || textNamesHost(row.message, lensHost),
    ),
  );
  let rawVisible = $derived(visibleLogRows(rawRows, follow ? null : anchorId));
  let unseen = $derived(countUnseen(rawRows, follow ? null : unseenFrom));

  const SOURCES: ReadonlyArray<{ value: SourceFilter; label: string }> = [
    { value: "both", label: "Both" },
    { value: "module", label: "Module" },
    { value: "optimizer", label: "Optimizer" },
  ];

  /** This view at another level: the source and the grouping kept (the raw view stays raw). */
  function levelHref(level: string): string {
    const params = new URLSearchParams({ source, level });
    if (!grouped) params.set("group", "0");
    if (text.trim() !== "") params.set("q", text);
    return `#/logs?${params.toString()}`;
  }

  /**
   * Another view of this page, in place: the address carries the choice and
   * keeps its other parameters. Between views that read both logs nothing
   * is fetched: they are filters over what is already here. Entering the
   * raw view starts following the newest entry at its faster interval;
   * leaving it reads the module's messages at once, from where they were
   * last read.
   */
  function setView(nextSource: SourceFilter, nextGrouped: boolean): void {
    const wasRaw = raw;
    source = nextSource;
    grouped = nextGrouped;
    replaceViewParams({
      ...(scope.isGlobal ? { source: nextSource === "both" ? null : nextSource } : {}),
      group: nextGrouped ? null : "0",
    });
    const nowRaw = nextSource === "optimizer" && !nextGrouped;
    if (nowRaw === wasRaw) return;
    poll.setIntervalMs(nowRaw ? RAW_POLL_MS : POLL_MS);
    if (nowRaw) {
      follow = true;
      anchorId = null;
      unseenFrom = null;
      void pinToNewestWhenRendered();
    } else {
      poll.invalidate();
    }
  }

  // The count, read out once the filters are quiet (never on a refresh).
  let countStatus = $state("");
  const announceCount = settledCount((status) => (countStatus = status));
  const announceFiltered = () =>
    announceCount(() => `Showing ${formatCount(filtered.length)} of ${formatCount(hostEntries.length)} entries`);

  /** The text filter, kept in the address in place (no history entry per keystroke). */
  function setText(value: string): void {
    text = value;
    replaceViewParams({ q: value.trim() === "" ? null : value });
    announceFiltered();
  }

  function onLogScroll() {
    if (!logEl) return;
    const atBottom = logEl.scrollHeight - logEl.scrollTop - logEl.clientHeight < 40;
    if (atBottom === follow) return;
    if (atBottom) {
      follow = true;
      anchorId = null;
      unseenFrom = null;
    } else {
      anchorId = rawVisible.length > 0 ? rawVisible[0].id : null;
      unseenFrom = optimizer.nextId;
      follow = false;
    }
  }

  function jumpToNewest() {
    follow = true;
    anchorId = null;
    unseenFrom = null;
    void tick().then(() => logEl?.scrollTo({ top: logEl.scrollHeight }));
  }

  function levelBadgeClass(level: string): string {
    return isKnownTimelineLevel(level) ? `level-badge-${level}` : "level-badge-debug";
  }

  function entriesText(n: number): string {
    return n === 1 ? "1 entry" : `${formatCount(n)} entries`;
  }

  function expandLabel(count: number): string {
    return count > MAX_GROUP_ENTRIES ? `Show the newest ${MAX_GROUP_ENTRIES} entries` : `Show ${count} entries`;
  }

  /** The entry's message as a button's context, so each "Show 4 entries" has a name of its own. */
  function buttonContext(text: string): string {
    const one = text.replace(/\s+/g, " ").trim();
    return one.length > 80 ? `${one.slice(0, 79)}…` : one;
  }

  function toggle(key: string) {
    expanded = { ...expanded, [key]: !expanded[key] };
  }
</script>

<!-- Log text is visitor-influenced: every segment renders as a text node;
     only an http(s) URL that parses becomes a link (linkify.ts). Kept on one
     line: the text keeps its whitespace (pre-wrap). -->
{#snippet linked(value: string)}{#each linkSegments(value) as segment, i (i)}{#if segment.kind === "link"}<a class="log-link" href={segment.href} target="_blank" rel="noopener noreferrer nofollow" referrerpolicy="no-referrer">{segment.text}</a>{@const inspect = inspectHrefForLink(segment.href)}{#if inspect !== null}<a class="log-inspect" href={inspect} aria-label={`Inspect ${segment.text}`} data-testid="log-inspect"></a>{/if}{:else}{segment.text}{/if}{/each}{/snippet}

<div class="page">
  <PageHeader
    title="Logs"
    subtitle={perVhost ? "The module log, which covers the whole server, newest first." : "Module log and optimizer log, newest first."}
    {updatedAt}
    refresh={{
      autoRefresh: poll.autoRefresh,
      intervalMs,
      onToggle: () => (poll.autoRefresh ? poll.stop() : poll.start()),
      onRefresh: () => poll.refresh(),
      failedParts: () => [
        ...(source !== "optimizer" ? [moduleError] : []),
        ...(source !== "module" ? [optimizerError] : []),
      ],
    }}
  />

  <!-- Both logs, newest first, is the intro under the title: the note says only how a view differs. -->
  {#if raw}
    <p class="note" data-testid="logs-scope-note">
      The optimizer log, oldest to newest; the list follows the newest entry until you scroll up.
    </p>
  {/if}
  {#if scope.publicByConfig}
    <p class="note" data-testid="logs-public-paths">{PUBLIC_PATHS_NOTE}</p>
  {/if}
  {#if messageQueriesHidden && !raw}
    <p class="note" data-testid="logs-query-hidden">{HIDDEN_QUERY_NOTE}</p>
  {/if}
  <p class="note" data-testid="logs-zone">Times are in your time zone ({localZoneText(Date.now())}); the module log is to the second.</p>

  {#if lensHost !== null}
    <p class="note" data-testid="logs-lens">
      {TERMS.hostFilter}: entries that name {lensHost}. Entries that name no host are hidden while the filter is on.
    </p>
  {/if}

  {#if levelParam}
    <p class="note" data-testid="logs-filter-note">
      {#if levelKnown}
        Showing {levelParam} entries and anything more severe.
      {:else}
        Showing all entries.
      {/if}
      <a href={levelHref("debug")}>Show all</a>
    </p>
  {/if}

  {#if poll.loading}
    <p class="loading">Loading logs…</p>
  {:else if isUnavailable(poll.error)}
    <UnavailableCard testid="logs-unavailable" />
  {:else if poll.error && allEntries.length === 0}
    <LoadError error={poll.error} noun="the logs" onretry={() => poll.refresh()} />
  {:else}
    <RefreshNotice error={poll.error} {updatedAt} nextAt={poll.nextAt} />

    {#if isUnavailable(moduleError) && source !== "optimizer"}
      <p class="notice source-note" data-testid="logs-module-off">
        The module log is turned off on this console.
      </p>
    {:else if moduleError && source !== "optimizer"}
      <ReadFailure title="Could not read the module log." error={moduleError} testid="logs-module-error" />
    {/if}
    {#if perVhost}
      <p class="notice source-note" data-testid="logs-per-vhost">
        The optimizer log covers the whole server, so this
        per-host console shows the module log only.
        {#if globalHref !== null}
          See both on the <a href={globalHref}>whole-server console</a>.
        {/if}
      </p>
    {:else if source !== "module" && optimizerError}
      {#if isHiddenFromPublic(optimizerError)}
        <p class="notice source-note" data-testid="logs-optimizer-hidden">{HIDDEN_LOG_NOTE}</p>
      {:else if isUnavailable(optimizerError)}
        <p class="notice source-note" data-testid="logs-optimizer-off">
          The optimizer log is turned off on this console.
        </p>
      {:else if optimizerError instanceof ApiError && optimizerError.status === 404}
        <p class="notice source-note" data-testid="logs-no-support">
          This module version cannot show the optimizer log; the module log is below.
        </p>
      {:else if optimizerError instanceof ApiError && optimizerError.status === 501}
        <p class="notice source-note" data-testid="logs-no-support">
          This optimizer version does not provide logs. Update the optimizer package.
        </p>
      {:else if errorCode(optimizerError) === "response_too_large"}
        <p class="notice source-note" data-testid="logs-too-large">
          The optimizer answered with a log page larger than the console accepts. The optimizer
          itself is running; the page asks again on the next refresh.
        </p>
      {:else if isDaemonUnavailable(optimizerError)}
        <p class="notice source-note" data-testid="logs-unreachable">
          The optimizer log is not shown. {optimizerUnavailableNote(optimizerError).detail}
        </p>
      {:else}
        <ReadFailure title="Could not read the optimizer log." error={optimizerError} testid="logs-optimizer-error" />
      {/if}
    {/if}
    {#if source !== "module" && !raw}
      {#if notes.restarts > 0}
        <p class="notice source-note" data-testid="logs-restart">
          The optimizer restarted {notes.restarts === 1 ? "once" : `${formatCount(notes.restarts)} times`} while this
          page was open; its earlier entries are kept.
        </p>
      {/if}
      {#if notes.dropped > 0}
        <p class="notice source-note" data-testid="logs-gap">
          {entriesText(notes.dropped)} dropped: the optimizer logged faster than this page reads,
          and its log ring moved on.
        </p>
      {/if}
      {#if notes.notRecorded > 0}
        <p class="notice source-note" data-testid="logs-shed">
          {entriesText(notes.notRecorded)} not recorded: the optimizer was logging faster than it could keep.
        </p>
      {/if}
    {/if}

    <div class="controls control-row">
      {#if scope.isGlobal}
        <fieldset class="choice control-group" data-testid="logs-source-filter">
          <legend>Source</legend>
          {#each SOURCES as option (option.value)}
            <label class="field-check">
              <input
                type="radio"
                name="logs-source"
                value={option.value}
                checked={source === option.value}
                onchange={() => setView(option.value, grouped)}
              />
              {option.label}
            </label>
          {/each}
        </fieldset>
      {/if}
      <fieldset class="choice control-group" data-testid="logs-level-filter">
        <legend>Level</legend>
        {#each TIMELINE_LEVELS as level (level)}
          <label class="field-check">
            <input type="checkbox" bind:checked={enabledLevels[level]} onchange={announceFiltered} />
            <span class="level-badge level-badge-{level}">{level} ({formatCount(counts[level])})</span>
          </label>
        {/each}
      </fieldset>
      <label class="toggle field-check">
        <input type="checkbox" checked={grouped} onchange={() => setView(source, !grouped)} />
        Group repeats
      </label>
      <div class="control-group">
      <input
        class="field field-search"
        type="search"
        placeholder="Filter the entries"
        aria-label="Filter the entries"
        data-testid="logs-search"
        value={text}
        oninput={(event) => setText(event.currentTarget.value)}
      />
      <span class="count field-text">Showing {formatCount(filtered.length)} of {formatCount(hostEntries.length)}</span>
      <span class="visually-hidden" role="status" data-testid="logs-count-status">{countStatus}</span>
      </div>
      <!-- The entries the filters show, as a text file, redacted as the diagnostics bundle is. -->
      <button type="button" class="btn btn-secondary" data-testid="logs-download" disabled={filtered.length === 0} onclick={downloadShown}>Download shown entries</button>
      <span class="visually-hidden" role="status" data-testid="logs-download-status">{downloadStatus}</span>
    </div>

    {#if allEntries.length === 0 && raw && optimizerError}
      <!-- The raw view reads the optimizer only: the note above says why it is empty. -->
    {:else if allEntries.length === 0}
      <EmptyState
        testid="logs-empty"
        title="No log entries yet"
        detail="Nothing has been logged since the server and the optimizer started; entries appear here as they happen."
      />
    {:else if rows.length === 0}
      <EmptyState
        testid="logs-none-match"
        title="No entries match the filters"
        detail={enabledLevels.info ? "" : "Info and debug entries are hidden; include them to see everything."}
        action={{ label: "Show all levels", href: levelHref("debug") }}
      />
    {:else if raw}
      <!-- The raw optimizer stream, as the old Optimizer Logs page showed it:
           oldest to newest, following the newest entry until the reader
           scrolls up, a marker where the stream broke. A scrolling region
           must take keyboard focus to be scrollable without a mouse (WCAG
           2.1.1); role="log" is not interactive, so Svelte's tabindex check
           does not know that. -->
      <!-- svelte-ignore a11y_no_noninteractive_tabindex -->
      <div
        class="timeline log-stream"
        role="log"
        aria-live="off"
        aria-label="Optimizer log entries"
        tabindex="0"
        data-testid="logs-timeline"
        bind:this={logEl}
        onscroll={onLogScroll}
      >
        {#each rawVisible as row (row.id)}
          {#if row.kind === "gap"}
            <div class="log-marker" data-testid="logs-gap">
              {entriesText(Math.max(0, row.toSeq - row.fromSeq - 1))} dropped: the optimizer logged faster than this
              page reads, and its log ring moved on.
            </div>
          {:else if row.kind === "restart"}
            <div class="log-marker" data-testid="logs-restart">
              The optimizer restarted; the entries above are from before the restart.
            </div>
          {:else if row.kind === "shed"}
            <div class="log-marker" data-testid="logs-shed">
              {entriesText(row.count)} not recorded: the optimizer was logging faster than it could keep.
            </div>
          {:else}
            <div class="log-line" role="article" aria-label={`${row.level} at ${formatLogTimestamp(row.ts)}`} data-testid="log-group" data-source="optimizer">
              <span class="log-time">{formatLogTimestamp(row.ts)}</span>
              <span class="log-level level-badge {levelBadgeClass(row.level)}">{row.level}</span>
              {#if row.source || row.module}
                <span class="log-where">{displayLogText(row.source)}{row.source && row.module ? "/" : ""}{displayLogText(row.module)}</span>
              {/if}
              <span class="log-text">{@render linked(displayLogText(row.message))}</span>
            </div>
          {/if}
        {/each}
      </div>
      {#if rawRows.length > rawVisible.length}
        <p class="note" data-testid="logs-render-cap">
          Showing {formatCount(rawVisible.length)} of {formatCount(rawRows.length)} rows; narrow the filters, or jump to
          the newest, to see others.
        </p>
      {/if}
      {#if !follow}
        <button type="button" class="btn btn-primary btn-jump" data-testid="logs-jump" onclick={jumpToNewest}>
          Jump to newest{unseen > 0 ? ` (${formatCount(unseen)} new)` : ""}
        </button>
      {/if}
    {:else}
      <!-- A scrolling region must take keyboard focus to be scrollable
           without a mouse (WCAG 2.1.1). -->
      <!-- svelte-ignore a11y_no_noninteractive_tabindex -->
      <div class="timeline" data-testid="logs-timeline" role="region" aria-label="Log entries" tabindex="0">
        <!-- One list item per entry, its source, level and time each named,
             so a screen reader hears where one entry ends. -->
        <!-- Safari drops the list role of a list drawn without markers: it is set explicitly. -->
        <!-- svelte-ignore a11y_no_redundant_roles -->
        <ol class="log-list" role="list" aria-label="Log entries, newest first">
        {#each visibleRows as row (row.key)}
          <li class="log-row log-row-{isKnownTimelineLevel(row.level) ? row.level : 'debug'}" data-testid="log-group" data-source={row.source}>
            <div class="log-meta">
              <span class="visually-hidden">Source:</span>
              <span class="badge badge-outline source-badge">{row.source === "module" ? "Module" : "Optimizer"}</span>
              <span class="visually-hidden">, level:</span>
              <span class="level-badge {levelBadgeClass(row.level)}">{row.level}</span>
              {#if row.lastTs !== null}
                <span class="visually-hidden">, {row.count > 1 ? "latest at" : "at"}</span>
                <time class="log-time" datetime={formatIsoTitle(row.lastTs)} title={formatIsoTitle(row.lastTs)}>{formatLogTimestamp(row.lastTs, row.source !== "module")}</time>
              {/if}
              {#if row.count > 1}
                <span class="log-repeats" data-testid="log-repeats" aria-hidden="true">×{formatCount(row.count)}</span>
                <span class="visually-hidden">, {entriesText(row.count)}</span>
              {/if}
              {#if row.where}
                <span class="log-where">{row.where}</span>
              {/if}
            </div>
            <div class="log-text">{@render linked(row.text)}</div>
            {#if row.count > 1}
              <button
                type="button"
                class="log-expand link-target"
                aria-expanded={expanded[row.key] === true}
                aria-label={`${expanded[row.key] ? "Hide entries" : expandLabel(row.count)}: ${buttonContext(row.text)}`}
                onclick={() => toggle(row.key)}
              >{expanded[row.key] ? "Hide entries" : expandLabel(row.count)}</button>
              {#if expanded[row.key]}
                <!-- svelte-ignore a11y_no_redundant_roles -->
                <ol class="log-entries" role="list" data-testid="log-entries">
                  {#each row.entries as entry, i (i)}
                    <li>
                      <span class="entry-time">{entry.ts === null ? "—" : formatLogTimestamp(entry.ts, row.source !== "module")}</span>
                      <span class="entry-text">{@render linked(entry.text)}</span>
                    </li>
                  {/each}
                </ol>
              {/if}
            {/if}
          </li>
        {/each}
        </ol>
      </div>
      {#if rows.length > visibleRows.length}
        <p class="note" data-testid="logs-render-cap">
          Showing the newest {formatCount(visibleRows.length)} of {formatCount(rows.length)} rows; narrow the filters to see others.
        </p>
      {/if}
    {/if}
  {/if}
</div>

<style>
  .source-note {
    margin: 0 0 var(--ps-space-sm);
  }

  .controls {
    margin-bottom: var(--ps-space-md);
    padding: var(--ps-space-sm) var(--ps-space-md);
    background: var(--ps-bg-secondary);
    border: 1px solid var(--ps-border-light);
    border-radius: var(--ps-border-radius);
  }

  .choice {
    margin: 0;
    padding: 0;
    border: none;
  }

  .choice legend {
    float: left;
    font-size: var(--ps-font-size-sm);
    font-weight: 600;
    color: var(--ps-text-secondary);
  }

  .choice label,
  .toggle {
    color: var(--ps-text);
  }

  .count {
    font-size: var(--ps-font-size-xs);
  }

  /* Positioned: the entries' screen-reader labels sit out of flow, and
     without a positioned ancestor here they would hang below the page. */
  .timeline {
    position: relative;
    display: flex;
    flex-direction: column;
    gap: 1px;
    max-height: 70vh;
    overflow-y: auto;
    overflow-x: hidden;
    border: 1px solid var(--ps-border);
    border-radius: var(--ps-border-radius);
  }

  .timeline:focus-visible {
    outline: 2px solid var(--ps-primary);
    outline-offset: 2px;
  }

  /* The raw optimizer stream keeps the old Optimizer Logs page's line layout. */
  .log-stream {
    display: block;
    max-height: 60vh;
    padding: var(--ps-space-xs) 0;
    background: var(--ps-bg-secondary);
    font-family: var(--ps-font-mono);
    font-size: var(--ps-font-size-sm);
  }

  .log-line {
    display: flex;
    align-items: baseline;
    gap: var(--ps-space-sm);
    padding: 1px var(--ps-space-sm);
    /* A visible boundary between rows, so a wrapped continuation line can
       never be mistaken for the start of another entry. */
    border-bottom: 1px solid var(--ps-border);
  }

  .log-line .log-time,
  .log-line .log-level,
  .log-line .log-where {
    flex-shrink: 0;
    white-space: nowrap;
  }

  .log-line .log-level {
    font-weight: 600;
    min-width: 5.5em;
  }

  .log-line .log-text {
    flex: 1;
  }

  .log-marker {
    text-align: center;
    color: var(--ps-text-secondary);
    padding: var(--ps-space-xs) var(--ps-space-sm);
    border-top: 1px dashed var(--ps-border);
    border-bottom: 1px dashed var(--ps-border);
    margin: var(--ps-space-xs) 0;
  }

  .btn-jump {
    margin-top: var(--ps-space-sm);
  }

  .log-list {
    display: flex;
    flex-direction: column;
    gap: 1px;
    list-style: none;
    margin: 0;
    padding: 0;
  }

  .log-row {
    padding: var(--ps-space-sm) var(--ps-space-md);
    background: var(--ps-bg);
    border-left: var(--ps-severity-rule-width) solid var(--ps-severity-info);
  }

  .log-row:nth-child(even) {
    background: var(--ps-bg-secondary);
  }

  .log-row-fatal {
    border-left-color: var(--ps-severity-fatal-bg);
  }

  .log-row-error {
    border-left-color: var(--ps-severity-error);
  }

  .log-row-warning {
    border-left-color: var(--ps-severity-warning);
  }

  /* Info and debug rows keep the neutral rule. */

  .log-meta {
    display: flex;
    align-items: center;
    flex-wrap: wrap;
    gap: var(--ps-space-sm);
    margin-bottom: var(--ps-space-xs);
  }

  .log-time,
  .log-repeats,
  .log-where,
  .entry-time {
    font-size: var(--ps-font-size-xs);
    color: var(--ps-text-secondary);
    font-variant-numeric: tabular-nums;
    white-space: nowrap;
  }

  /* Long lines (URLs up to 4 KiB) wrap instead of being cut off. */
  .log-text,
  .entry-text {
    font-size: var(--ps-font-size-sm);
    font-family: var(--ps-font-mono);
    line-height: 1.4;
    white-space: pre-wrap;
    overflow-wrap: anywhere;
    min-width: 0;
  }

  .log-link,
  .log-inspect {
    color: var(--ps-primary);
  }

  /* The way to the URL's page in this console: a mark after the URL, with
     room to hit it. */
  .log-inspect {
    margin-left: var(--ps-space-xs);
    font-size: var(--ps-font-size-xs);
  }

  .log-inspect::after {
    content: "inspect";
  }

  .log-expand {
    margin-top: var(--ps-space-xs);
    padding: 0;
    border: none;
    background: none;
    color: var(--ps-primary);
    font-size: var(--ps-font-size-xs);
    text-decoration: underline;
    cursor: pointer;
  }

  .log-entries {
    margin: var(--ps-space-xs) 0 0;
    padding-left: var(--ps-space-lg);
    display: grid;
    gap: 2px;
  }

  .log-entries li {
    display: flex;
    gap: var(--ps-space-sm);
    min-width: 0;
  }

  @media (max-width: 600px) {
    .controls {
      flex-direction: column;
      align-items: flex-start;
    }

    .count {
      margin-left: 0;
    }

    .log-entries li {
      flex-wrap: wrap;
    }

    .log-line {
      flex-wrap: wrap;
    }
  }
</style>

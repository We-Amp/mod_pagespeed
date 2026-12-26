<!--
  SPDX-License-Identifier: Apache-2.0
  Copyright (c) 2024-2026 We-Amp B.V.
-->

<script lang="ts">
  import { hostSavingsView } from "$lib/utils/host-savings";
  import { wholeServerReach } from "$lib/whole-server-reach.svelte";
  import { openHref } from "$lib/utils/whole-server-reach";
  // URLs: the optimizer's URL index, read whole up to a cap — the
  // index-level answer to "what happened to URL X?". Whole-server console
  // only: the module gates the leaves (403 on a per-vhost console) and a
  // module without them answers 404; both render as explanations.
  //
  // One composite poller (health + cooldowns + the urls page); the page
  // keys its state off the urls answer. allSettled never rejects, so a
  // failed leaf shows its explanation instead of a stale-data notice — with
  // one exception: a busy (429) urls answer is rethrown so the poller's
  // busy rule applies (keep the last view, retry; poller.ts), rather than
  // blanking the table behind an error until the next poll.
  import { onDestroy } from "svelte";
  import { usePolling } from "$lib/api/polling.svelte";
  import { activeLensHost } from "$lib/host-lens.svelte";
  import { TERMS, capitalize } from "$lib/data/terms";
  import { isBusyAnswer } from "$lib/api/poller";
  import { useConsole } from "$lib/api/context";
  import { ApiError, isUnavailable } from "$lib/api/client";
  import UnavailableCard from "$lib/UnavailableCard.svelte";
  import LoadError from "$lib/LoadError.svelte";
  import InspectUrlForm from "$lib/InspectUrlForm.svelte";
  import PageHeader from "$lib/PageHeader.svelte";
  import SortableHeader from "$lib/SortableHeader.svelte";
  import { formatCount, formatCountOf } from "$lib/utils/format";
  import { settledCount } from "$lib/utils/filter-status";
  import {
    cooldownReasonLabel,
    errorCode,
    isDaemonUnavailable,
    optimizerUnavailableNote,
    normalizeCooldowns,
    wholeServerConsoleOnlyError,
  } from "$lib/utils/daemon";
  import { knownPerVhostScope, scopeSettled } from "$lib/utils/config-scope";
  import { MIN_OPTIMIZER_VERSION, optimizerFloor } from "$lib/utils/overview";
  import {
    URLS_PAGE_SIZE,
    URL_LIST_SUMMARY,
    buildUrlRows,
    DEFAULT_URL_SORT,
    detailHref,
    globalConsoleUrlsHref,
    nextUrlSortState,
    urlSortChoices,
    urlSortChoiceValue,
    indexTotal,
    pageStart,
    pageWindow,
    readWholeIndex,
    urlsViewFromParams,
    urlsViewParams,
    type UrlSortState,
    type WholeIndex,
  } from "$lib/utils/urls-api";
  import { router } from "$lib/router.svelte";
  import { replaceViewParams } from "$lib/utils/view-address";
  import { PURGE_TEXT } from "$lib/utils/purge";
  import { HIDDEN_QUERY_NOTE, queryValuesHidden } from "$lib/utils/public-reader";

  const { api, scope, lens } = useConsole();

  // The page and filter live in the address too (written in place),
  // so a URL's page can send the reader back to the same view.
  const linked = urlsViewFromParams(router.params);
  let offset = $state(linked.offset);
  let search = $state(linked.q);
  let sort = $state<UrlSortState>(DEFAULT_URL_SORT);
  const remember = () => replaceViewParams(urlsViewParams({ offset, q: search }));
  let updatedAt = $state<number | null>(null);
  let lensHost = $derived(activeLensHost(scope, lens));
  // A real refusal of the URL index, remembered for this page's lifetime:
  // a later read (an auto-refresh turned back on) settles that slot locally.
  let urlsRefusal: Error | null = null;
  // The whole index is read at most every INDEX_EVERY_MS (it can run to a few
  // hundred KB); health, cooldowns and serves keep the page's 10 s. Refresh,
  // Try again and a new host filter read it at once.
  const INDEX_EVERY_MS = 60_000;
  let lastIndex: { at: number; value: WholeIndex } | null = null;
  let indexNow = true;
  function readIndex(): Promise<WholeIndex> {
    if (!indexNow && lastIndex !== null && Date.now() - lastIndex.at < INDEX_EVERY_MS) return Promise.resolve(lastIndex.value);
    indexNow = false;
    return readWholeIndex((at, limit) => api.daemonCacheUrls(at, limit, activeLensHost(scope, lens) ?? undefined)).then(
      (value) => {
        lastIndex = { at: Date.now(), value };
        return value;
      },
      (e: unknown) => {
        lastIndex = null;
        throw e;
      },
    );
  }
  function refreshNow() {
    indexNow = true;
    return poll.refresh();
  }

  const poll = usePolling(
    () =>
      Promise.allSettled([
        api.daemonHealth(),
        api.daemonCooldowns(),
        // cache/urls is whole-server only (403 whole_server_console_only on
        // a per-vhost console). Once /config has settled the scope, asking
        // again would only reproduce the same 403 -- skip the request and
        // settle this slot locally instead.
        // The first read of a visit waits for the scope (scopeSettled).
        scopeSettled(scope).then(() =>
          urlsRefusal !== null
            ? Promise.reject(urlsRefusal)
            : knownPerVhostScope(scope.config, scope.isGlobal)
            ? Promise.reject(wholeServerConsoleOnlyError())
            : readIndex(),
        ),
        // The optimizer's serves per host order the list (most served first);
        // without them the list keeps its URL order.
        scopeSettled(scope).then(() => (knownPerVhostScope(scope.config, scope.isGlobal) ? null : api.daemonStats())),
      ]).then((results) => {
        const urls = results[2];
        if (urls.status === "rejected" && isBusyAnswer(urls.reason)) throw urls.reason;
        // A real 403 reached before /config settled the scope (the race on
        // first load): terminal for this page's lifetime. The poller stops,
        // and the refusal is remembered, so turning auto-refresh back on
        // never asks the refused leaf again.
        if (
          urls.status === "rejected" &&
          urls.reason instanceof Error &&
          (errorCode(urls.reason) === "whole_server_console_only" || isUnavailable(urls.reason))
        ) {
          urlsRefusal = urls.reason;
          poll.stop();
        }
        updatedAt = Date.now();
        return results;
      }),
    10000,
  );

  // A new lens host reads the index again, and the list starts at its first page.
  onDestroy(
    lens.onChange(() => {
      offset = 0;
      remember();
      indexNow = true;
      poll.invalidate();
    }),
  );

  let urlsResult = $derived(poll.data?.[2]);
  let urlsData = $derived(
    urlsResult?.status === "fulfilled" ? urlsResult.value : null,
  );
  let urlsError = $derived<Error | null>(
    urlsResult?.status === "rejected" ? urlsResult.reason : null,
  );
  let healthData = $derived(
    poll.data?.[0]?.status === "fulfilled" ? poll.data[0].value : null,
  );
  let cooldowns = $derived(
    normalizeCooldowns(
      poll.data?.[1]?.status === "fulfilled" ? poll.data[1].value : null,
    ),
  );

  let hostServes = $derived.by(() => {
    const stats = poll.data?.[3];
    const view = stats?.status === "fulfilled" && stats.value !== null ? hostSavingsView(stats.value.serve_savings_by_host) : null;
    return new Map((view?.hosts ?? []).map((r) => [r.host, r.hits] as const));
  });

  // Every row read, filtered and sorted here (the index has neither); the
  // note under the table says what that covers. Under a lens only that
  // host's rows: the previous host's rows, still shown until the new answer
  // arrives, never appear under the new lens.
  let rows = $derived(
    buildUrlRows(urlsData ?? undefined, cooldowns, search, sort, lensHost, hostServes),
  );
  // One page of the list at a time; an offset past the end shows the last page.
  let start = $derived(pageStart(offset, rows.length));
  let pageRows = $derived(rows.slice(start, start + URLS_PAGE_SIZE));
  let pageCount = $derived(
    urlsData && Array.isArray(urlsData.urls) ? urlsData.urls.length : 0,
  );
  // The rows this page shows before the filter box: under a host filter only
  // that host's, and never an entry the row builder drops as garbage.
  let shownRows = $derived(buildUrlRows(urlsData ?? undefined, cooldowns, "", DEFAULT_URL_SORT, lensHost));
  let shownCount = $derived(shownRows.length);
  // The window over the filtered list.
  let win = $derived(pageWindow(start, rows.length));
  // The index's own total, and whether every row of it was read. Under a
  // host filter the index's total is the host's only when the answer was
  // narrowed to it (every row read is the host's).
  let complete = $derived(urlsData?.complete !== false);
  let total = $derived(lensHost === null || shownCount === pageCount ? indexTotal(urlsData ?? undefined) : null);
  // Columns that would say nothing are left out: Host under a host filter
  // (every row is that host), On hold when no row on the page is on hold.
  let showHost = $derived(lensHost === null);
  let showOnHold = $derived(shownRows.some((row) => row.cooldown !== null));

  // The count, read out once the filter box is quiet (never on a refresh).
  let countStatus = $state("");
  const announceCount = settledCount((text) => (countStatus = text));


  let belowFloor = $derived(
    healthData !== null && optimizerFloor(healthData.version) === "below",
  );
  // The index is whole-server only: a per-host console shows no list.
  let perVhostOnly = $derived(
    knownPerVhostScope(scope.config, scope.isGlobal) || (urlsError !== null && errorCode(urlsError) === "whole_server_console_only"),
  );
  let globalHref = $derived(openHref(globalConsoleUrlsHref(api.basePath), wholeServerReach.state));

  function goToPage(requested: number) {
    offset = Math.max(0, requested);
    remember();
  }

  /** What the filter and the order cover, in words. */
  let coverText = $derived.by(() => {
    const of = lensHost !== null ? ` of ${lensHost}` : "";
    if (complete) return `Filter and sort apply to ${shownCount === 1 ? "the one URL" : `all ${formatCount(shownCount)} URLs`}${of} in the index.`;
    const held = total !== null ? `The index holds ${formatCountOf(total, "URL", "URLs")}${of}; filter` : "Filter";
    const busy = urlsData?.busy === true ? "The optimizer was busy before the whole index was read, so this list is not complete. " : "";
    return `${busy}${held} and sort apply to the first ${formatCountOf(pageCount, "URL", "URLs")} read.`;
  });

  /** The order in force, in words. */
  function orderText(state: UrlSortState): string {
    const dir = state.asc ? "ascending" : "descending";
    switch (state.key) {
      case "traffic":
        return hostServes.size > 0
          ? "Sorted by host (busiest first), then URL."
          : "Sorted by host, then URL (no responses per host reported yet).";
      case "url":
        return `Sorted by URL, ${dir}.`;
      case "host":
        return `Sorted by host, ${dir}.`;
      default:
        return state.asc ? "Sorted by stored entries, fewest first." : "Sorted by stored entries, most first.";
    }
  }

  function onsort(key: UrlSortState["key"]) {
    sort = nextUrlSortState(sort, key);
    goToPage(0);
  }

  /** The phone's "Sort by" choices: each order the header buttons give, named in words. */
  let sortChoices = $derived(urlSortChoices(showHost, sort));

  function onsortChoice(value: string) {
    const [key, dir] = value.split(":") as [UrlSortState["key"], string];
    sort = { key, asc: dir === "asc" };
    goToPage(0);
  }
</script>

<div class="page">
  <PageHeader
    title="URLs"
    subtitle={URL_LIST_SUMMARY}
    updatedAt={updatedAt}
    refresh={{
      autoRefresh: poll.autoRefresh,
      intervalMs: 10000,
      onToggle: () => (poll.autoRefresh ? poll.stop() : poll.start()),
      onRefresh: () => refreshNow(),
      failedParts: () => [urlsError],
    }}
  />

  {#if lensHost !== null}
    <p class="note" data-testid="urls-lens">{TERMS.hostFilter}: URLs of {lensHost} only.</p>
  {/if}

  {#snippet pager(place: "top" | "bottom")}
    <div class="pager control-group" data-testid={place === "bottom" ? "urls-pager" : "urls-pager-top"}>
      <button class="btn btn-secondary" data-testid={place === "bottom" ? "urls-prev" : "urls-prev-top"} disabled={start === 0} onclick={() => goToPage(start - URLS_PAGE_SIZE)}>Previous</button>
      <span class="pager-window field-text">{win.from}–{win.to} of {formatCount(win.total)}</span>
      <button class="btn btn-secondary" data-testid={place === "bottom" ? "urls-next" : "urls-next-top"} disabled={!win.hasMore} onclick={() => goToPage(start + URLS_PAGE_SIZE)}>Next</button>
    </div>
  {/snippet}

  {#if poll.loading}
    <p class="loading">Loading the URL index…</p>
  {:else if urlsError && !urlsData}
    {#if errorCode(urlsError) === "whole_server_console_only"}
      <div class="empty-state" data-testid="urls-per-vhost">
        <p class="empty-title">Whole-server console only</p>
        <p class="empty-detail">
          The optimizer keeps one URL index for all hosts.
          {#if globalHref !== null}
            Open it on the <a href={globalHref}>whole-server console</a>.
          {:else}
            Open it on the whole-server console.
          {/if}
        </p>
      </div>
    {:else if isUnavailable(urlsError)}
      <UnavailableCard testid="urls-unavailable" />
    {:else if urlsError instanceof ApiError && (urlsError.status === 404 || urlsError.status === 501)}
      <div class="empty-state" data-testid="urls-no-support">
        <p class="empty-title">The URL index is not available here</p>
        <p class="empty-detail">
          {#if urlsError.status === 404}
            This module version cannot show the optimizer's URL
            index; the rest of the console works as before.
          {:else if belowFloor && typeof healthData?.version === "string"}
            The URL index needs optimizer {MIN_OPTIMIZER_VERSION} or newer. This one is {healthData.version}.
          {:else}
            This optimizer version has no URL index.
          {/if}
        </p>
      </div>
    {:else if isDaemonUnavailable(urlsError)}
      <div class="empty-state" data-testid="urls-unreachable">
        <p class="empty-title">{optimizerUnavailableNote(urlsError).title}</p>
        <p class="empty-detail">{optimizerUnavailableNote(urlsError).detail}</p>
      </div>
    {:else}
      <LoadError error={urlsError} noun="the URL list" onretry={() => refreshNow()} />
    {/if}
  {:else if urlsData}
    {#if pageCount === 0}
      <div class="empty-state" data-testid="urls-empty">
        <p class="empty-title">No URLs recorded yet</p>
        <p class="empty-detail">
          The optimizer records URLs here as it optimizes them.
        </p>
      </div>
    {:else if shownCount === 0}
      <!-- Under a host filter, the rows read can hold none of that host's URLs. -->
      <div class="empty-state" data-testid="urls-none-shown">
        <p class="empty-title">
          {lensHost !== null ? `No URLs of ${lensHost} in the index` : "No URLs to show from the index"}{complete ? "" : ` (first ${formatCountOf(pageCount, "URL", "URLs")} read)`}
        </p>
        <p class="empty-detail">Paste the full URL in Look up any URL below.</p>
      </div>
    {:else}
      <!-- The table's toolbar: the filter with its count, and the pager. -->
      <div class="urls-toolbar" data-testid="urls-toolbar">
        <div class="control-group">
          <input
            class="field field-search"
            type="search"
            placeholder="Filter URLs"
            aria-label="Filter URLs"
            aria-describedby="urls-filter-note"
            data-testid="urls-search"
            bind:value={search}
            oninput={() => {
              offset = 0;
              remember();
              announceCount(() => `${formatCount(rows.length)} of ${formatCount(shownCount)} URLs`);
            }}
          />
          {#if search.trim() !== ""}
            <span class="field-text urls-count" data-testid="urls-count">{formatCount(rows.length)} of {formatCount(shownCount)}</span>
          {/if}
          <span class="visually-hidden" role="status" data-testid="urls-count-status">{countStatus}</span>
        </div>
        {@render pager("top")}
      </div>
      <p class="note urls-filter-note" id="urls-filter-note" data-testid="urls-filter-note">
        {coverText}
      </p>
      {#if queryValuesHidden(urlsData)}
        <p class="note" data-testid="urls-query-hidden">{HIDDEN_QUERY_NOTE}</p>
      {/if}
      <!-- The order in force, and the way back to the default one. -->
      <p class="note urls-order" data-testid="urls-order">
        {orderText(sort)}
        {#if sort.key !== "traffic"}
          <button type="button" class="btn btn-secondary btn-compact" data-testid="urls-order-default" onclick={() => { sort = DEFAULT_URL_SORT; goToPage(0); }}>Reset sort</button>
        {/if}
      </p>
      <!-- On a phone the header is clipped: the order is chosen here instead. -->
      <label class="urls-sort-phone" data-testid="urls-sort-phone">
        Sort by
        <select value={urlSortChoiceValue(sort)} onchange={(e) => onsortChoice(e.currentTarget.value)}>
          {#each sortChoices as c (c.value)}
            <option value={c.value}>{c.label}</option>
          {/each}
        </select>
      </label>
      <!-- A table that may scroll sideways is a named region that takes keyboard focus (WCAG 2.1.1). -->
      <!-- svelte-ignore a11y_no_noninteractive_tabindex -->
      <div class="table-frame reads-across-container" role="region" aria-label={TERMS.urlIndex} tabindex="0">
        <table data-testid="urls-table" class="data card-table reads-across">
          <thead>
            <tr>
              <SortableHeader label="URL" active={sort.key === "url"} ascending={sort.asc} onsort={() => onsort("url")} />
              {#if showHost}
                <SortableHeader label="Host" active={sort.key === "host"} ascending={sort.asc} onsort={() => onsort("host")} />
              {/if}
              <SortableHeader
                label="Stored entries"
                title="Optimized variants plus the original and bookkeeping records."
                active={sort.key === "variants"}
                ascending={sort.asc}
                onsort={() => onsort("variants")}
                align={showOnHold ? "right" : "left"}
              />
              {#if showOnHold}
                <th scope="col">{capitalize(TERMS.onHold)}</th>
              {/if}
            </tr>
          </thead>
          <tbody>
            {#each pageRows as row (row.rowKey)}
              <tr>
                <th scope="row" class="url-cell" data-label="URL">
                  {#if row.key !== null}
                    <a class="url-text" href={detailHref(row.key, { fromIndex: true })}><span class="url-origin">{row.origin}</span>{row.display.slice(row.origin.length)}</a>
                  {:else}
                    <span class="url-origin">{row.origin}</span>{row.display.slice(row.origin.length)}
                    <span class="url-note">({row.queryHidden ? "query hidden" : "incomplete entry"})</span>
                  {/if}
                </th>
                {#if showHost}
                  <td data-label="Host">{row.host}</td>
                {/if}
                <td class={showOnHold ? "num" : "count-last"} data-label="Stored entries">{formatCount(row.variants)}</td>
                {#if showOnHold}
                  <td data-label={capitalize(TERMS.onHold)}>
                    {#if row.cooldown}
                      <span class="badge badge-tint-warning">{cooldownReasonLabel(row.cooldown.reason) ?? capitalize(TERMS.onHold)}</span>
                    {:else}
                      —
                    {/if}
                  </td>
                {/if}
              </tr>
            {/each}
          </tbody>
        </table>
      </div>
      {#if rows.length === 0}
        <p class="muted no-match" data-testid="urls-no-match">
          No match among {formatCountOf(shownCount, "URL", "URLs")}. Paste the full URL in Look up any URL below.
        </p>
      {/if}
      {@render pager("bottom")}
      <p class="note" data-testid="urls-entries-note">Stored entries: optimized variants plus the original and bookkeeping records.</p>
      <p class="note" data-testid="urls-purge-note">{PURGE_TEXT.urlListNote}</p>
    {/if}
  {/if}

  <!-- A URL goes straight to its page, whether or not the list holds it. -->
  <section class="card urls-lookup" data-testid="urls-lookup" aria-labelledby="urls-lookup-heading">
    <h2 class="card-title" id="urls-lookup-heading">Look up any URL</h2>
    <InspectUrlForm />
  </section>
</div>

<style>
  .no-match {
    padding: var(--ps-space-md);
    text-align: center;
  }

  .url-cell {
    font-family: var(--ps-font-mono);
    word-break: break-all;
  }

  /* A URL keeps its own width up to a maximum and wraps within it, so the
     column neither squeezes it nor pushes the short columns away. */
  .url-text {
    display: block;
    width: max-content;
    /* At most half the table's frame, so the host and count columns keep their room (1024 px and up). */
    max-width: min(var(--ps-url-column-max), 50cqi);
    /* The column's cells do not wrap in a wide frame (reads-across); the URL does, within its width. */
    white-space: normal;
    /* The URL wraps inside its own column, never over the next one. */
    overflow-wrap: anywhere;
  }

  /* The phone's card rows: the URL simply wraps in the card. (640px: the
     card layout's breakpoint.) */
  .urls-sort-phone {
    display: none;
  }

  @media (max-width: 640px) {
    .url-text {
      width: auto;
      max-width: none;
    }

    .urls-sort-phone {
      display: flex;
      align-items: center;
      gap: var(--ps-space-sm);
      margin: 0 0 var(--ps-space-sm);
      font-size: var(--ps-font-size-sm);
    }

    /* The card row's "URL" label stays one word beside a long URL. */
    .url-cell::before {
      flex-shrink: 0;
      word-break: normal;
    }
  }

  /* The path reads first: the scheme and host part is secondary. Underlined
     on hover and focus only, in this table. */
  .url-text {
    color: var(--ps-text);
    text-decoration: none;
  }

  .url-text:hover,
  .url-text:focus-visible {
    text-decoration: underline;
  }

  .url-origin {
    color: var(--ps-text-secondary);
  }

  /* As the last column it takes the spare width: its count starts at the
     column's left, next to the column before it. */
  .count-last {
    font-variant-numeric: tabular-nums;
    white-space: nowrap;
  }

  .urls-toolbar {
    display: flex;
    flex-wrap: wrap;
    align-items: center;
    justify-content: space-between;
    gap: var(--ps-space-sm) var(--ps-space-md);
  }

  .urls-toolbar .pager {
    margin: 0;
  }

  .urls-filter-note {
    margin-top: var(--ps-space-xs);
  }

  .urls-count {
    font-size: var(--ps-font-size-sm);
    font-variant-numeric: tabular-nums;
  }

  .urls-lookup {
    margin-top: var(--ps-space-lg);
  }

  .url-note {
    color: var(--ps-text-secondary);
    font-size: var(--ps-font-size-xs);
  }

  .pager {
    margin: var(--ps-space-md) 0;
  }

  .pager-window {
    font-size: var(--ps-font-size-sm);
    font-variant-numeric: tabular-nums;
  }
</style>

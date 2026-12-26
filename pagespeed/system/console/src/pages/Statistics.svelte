<!--
  SPDX-License-Identifier: Apache-2.0
  Copyright (c) 2024-2026 We-Amp B.V.
-->

<script lang="ts">
  import { NOT_RECORDED_COUNTERS } from "$lib/data/stat-descriptions";
  import ScopeChip from "$lib/ScopeChip.svelte";
  import { usePolling } from "$lib/api/polling.svelte";
  import LoadError from "$lib/LoadError.svelte";
  import PageHeader from "$lib/PageHeader.svelte";
  import RefreshNotice from "$lib/RefreshNotice.svelte";
  import SortableHeader from "$lib/SortableHeader.svelte";
  import {
    DEFAULT_SORT,
    CACHE_FAMILIES,
    CACHE_STORAGE_HREF,
    NOT_RECORDED_FAMILY,
    buildRows,
    groupStatRows,
    WHOLE_SERVER_FAMILIES,
    serverWideNames,
    wholeServerFamilyNote,
    loadDeltaColumn,
    loadDescriptionColumn,
    nameSegments,
    nextSortState,
    saveDeltaColumn,
    saveDescriptionColumn,
    statValueText,
    type SortKey,
    type SortState,
  } from "$lib/utils/stat-table";
  import { formatCount } from "$lib/utils/format";
  import { settledCount } from "$lib/utils/filter-status";
  import { statisticsScopeLine } from "$lib/utils/config-scope";
  import { useConsole } from "$lib/api/context";
  import { router } from "$lib/router.svelte";

  const { api, scope } = useConsole();

  /** The first successful poll's variables; "since open" is measured from here. */
  let baseline = $state<Record<string, number> | null>(null);
  let updatedAt = $state<number | null>(null);
  const stats = usePolling(
    () =>
      api.getStats().then((s) => {
        updatedAt = Date.now();
        if (baseline === null && s.variables) baseline = { ...s.variables };
        return s;
      }),
    5000,
  );

  // Counters outside the shared cache families that a host's answer holds for the whole server: marked in their own row.
  let serverWide = $derived(serverWideNames(stats.data, scope.isGlobal));

  let search = $state("");
  let sort = $state<SortState>({ ...DEFAULT_SORT });
  let showDescriptions = $state(loadDescriptionColumn());
  // The retired Console page's address lands here with delta=1
  // (redirects.ts): its Δ column is turned on, and stays on as the viewer's
  // choice until they turn it off.
  const deltaRequested = router.params.get("delta") === "1";
  if (deltaRequested) saveDeltaColumn(true);
  let showDelta = $state(deltaRequested || loadDeltaColumn());
  let hideZero = $state(false);
  // On a phone the description sits under the counter's name, so the name
  // and its value both fit the screen; a wider window gives it its own column.
  // With the change column on, a phone has no room for it: the name's title
  // still carries it.
  const PHONE_MAX_WIDTH = 640;
  let innerWidth = $state(window.innerWidth);
  let phone = $derived(innerWidth <= PHONE_MAX_WIDTH);
  let descriptionsInline = $derived(showDescriptions && phone && !showDelta);
  let descriptionColumn = $derived(showDescriptions && !phone);

  let deltas = $derived.by(() => {
    if (baseline === null || !stats.data?.variables) return null;
    const map = new Map<string, number>();
    for (const [name, value] of Object.entries(stats.data.variables)) {
      const first = baseline[name];
      if (typeof first === "number" && Number.isFinite(first) && Number.isFinite(value)) {
        map.set(name, value - first);
      }
    }
    return map;
  });

  let entries = $derived(buildRows(stats.data?.variables, search, sort, deltas, hideZero));
  let groups = $derived(groupStatRows(entries));

  // The count leaves out the counters this release never records: they sit in their own closed group.
  let totalCount = $derived(
    stats.data?.variables ? Object.keys(stats.data.variables).filter((n) => !NOT_RECORDED_COUNTERS.has(n)).length : 0,
  );
  let shownCount = $derived(entries.filter((e) => !NOT_RECORDED_COUNTERS.has(e.name)).length);

  // The count, read out once the search box is quiet (never on a refresh).
  let countStatus = $state("");
  const announceCount = settledCount((text) => (countStatus = text));

  // A real server reports hundreds of counters: past this many, a family
  // starts collapsed (except Page rewriting, KEY_GROUP) so the page is not tens of
  // thousands of pixels tall. A search opens every family that matches, and
  // a family the reader opened or closed stays as they left it.
  const COLLAPSE_ABOVE = 60;
  const KEY_GROUP = "rewriting";
  let groupToggled = $state<Record<string, boolean>>({});
  // A new search starts from what it matches: an earlier manual close does
  // not hide a group the search found.
  function groupOpen(group: { key: string }): boolean {
    if (group.key in groupToggled) return groupToggled[group.key];
    // Counters that always read 0 start closed; a search that finds them opens them.
    if (group.key === NOT_RECORDED_FAMILY.key) return search.trim() !== "";
    if (search.trim() !== "" || entries.length <= COLLAPSE_ABOVE) return true;
    return group.key === KEY_GROUP;
  }

  function toggleSort(key: SortKey) {
    sort = nextSortState(sort, key);
  }

  function toggleDescriptions() {
    showDescriptions = !showDescriptions;
    saveDescriptionColumn(showDescriptions);
  }

  function toggleDeltaColumn() {
    showDelta = !showDelta;
    saveDeltaColumn(showDelta);
  }

  function toggleAutoRefresh() {
    if (stats.autoRefresh) {
      stats.stop();
    } else {
      stats.start();
    }
  }
</script>

<svelte:window bind:innerWidth />

<div class="page">
  <PageHeader
    title="Statistics"
    sticky
    subtitle="Every counter the module keeps. Most reset when the web server restarts or reloads."
    updatedAt={updatedAt}
    refresh={{
      autoRefresh: stats.autoRefresh,
      intervalMs: 5000,
      onToggle: toggleAutoRefresh,
      onRefresh: () => stats.refresh(),
    }}
  >
    {#snippet toolbar()}
      <div class="control-group">
      <input
        type="search"
        class="search-input field field-search"
        placeholder="Search counters"
        aria-label="Search counters"
        bind:value={search}
        oninput={() => {
          groupToggled = {};
          announceCount(() => `${shownCount} of ${totalCount} counters`);
        }}
      />
      <span class="count field-text" data-testid="statistics-count">{shownCount} of {totalCount} counters</span>
      <span class="visually-hidden" role="status" data-testid="statistics-count-status">{countStatus}</span>
      </div>
      <div class="control-group">
      <label class="toggle field-check">
        <input type="checkbox" checked={showDescriptions} onchange={toggleDescriptions} />
        Show descriptions
      </label>
      <label class="toggle field-check">
        <input type="checkbox" checked={showDelta} onchange={toggleDeltaColumn} />
        Change since opened
      </label>
      <label class="toggle field-check">
        <input type="checkbox" bind:checked={hideZero} data-testid="statistics-hide-zero" />
        Hide zero values
      </label>
      </div>
    {/snippet}
  </PageHeader>
  <p class="note statistics-scope" data-testid="statistics-scope">{statisticsScopeLine(scope.isGlobal, scope.host, scope.config?.perHostStatistics)}</p>


  {#if stats.loading}
    <p class="loading">Loading statistics…</p>
  {:else if stats.error && !stats.data}
    <LoadError error={stats.error} noun="the statistics" onretry={() => stats.refresh()} />
  {:else}
    <RefreshNotice error={stats.error} {updatedAt} nextAt={stats.nextAt} />

    <!-- On a wide window the groups flow into columns; with descriptions
         shown each column needs more room to stay readable. -->
    <div class="stat-groups" class:stat-groups-described={descriptionColumn}>
    {#each groups as group (group.key)}
      {@const familyNote = scope.isGlobal ? null : wholeServerFamilyNote(group.key)}
      <details class="stat-group" open={groupOpen(group)}>
        <summary
          aria-label="{group.label}, {group.rows.length} {group.rows.length === 1 ? 'counter' : 'counters'}{familyNote !== null ? ', whole server' : ''}"
          onclick={(e) => {
            e.preventDefault();
            groupToggled[group.key] = !groupOpen(group);
          }}
        >{group.label} <span class="stat-group-count">{group.rows.length}</span>{#if !scope.isGlobal && WHOLE_SERVER_FAMILIES.has(group.key)}<ScopeChip label="whole server" />{/if}</summary>
        {#if familyNote !== null}
          <p class="note stat-group-note" id="stat-group-note-{group.key}" data-testid="stat-group-whole-server-{group.key}">{familyNote}</p>
        {/if}
        {#if CACHE_FAMILIES.has(group.key)}
          <p class="note stat-group-note" data-testid="stat-group-storage-{group.key}">How large the caches are and how they answer lookups: <a href={CACHE_STORAGE_HREF}>Storage, on the Cache page</a>.</p>
        {/if}
        <!-- A table that may scroll sideways is a named region that takes keyboard focus (WCAG 2.1.1). -->
        <!-- svelte-ignore a11y_no_noninteractive_tabindex -->
        <div
          class="table-frame"
          role="region"
          aria-label="{group.label} statistics"
          aria-describedby={familyNote !== null ? `stat-group-note-${group.key}` : undefined}
          tabindex="0"
        >
          <table class="data data-dense stat-table" class:stat-table-delta={showDelta}>
            <colgroup>
              <col />
              <col class="value-col" />
              {#if showDelta}<col class="value-col" />{/if}
              {#if descriptionColumn}<col class="desc-col" />{/if}
            </colgroup>
            <thead>
              <tr>
                <SortableHeader label="Name" active={sort.key === "name"} ascending={sort.asc} onsort={() => toggleSort("name")} />
                <SortableHeader label="Value" align="right" active={sort.key === "value"} ascending={sort.asc} onsort={() => toggleSort("value")} />
                {#if showDelta}
                  <SortableHeader label="Change since opened" align="right" active={sort.key === "delta"} ascending={sort.asc} onsort={() => toggleSort("delta")} />
                {/if}
                {#if descriptionColumn}<th scope="col" class="desc-head">Description</th>{/if}
              </tr>
            </thead>
            <tbody>
              {#each group.rows as entry (entry.name)}
                {@const valueText = statValueText(entry.name, entry.value)}
                <tr>
                  <th scope="row" class="name-cell" title={entry.description}>
                    {#each nameSegments(entry.name) as part, i (i)}{part}<wbr />{/each}{#if serverWide.has(entry.name) && !WHOLE_SERVER_FAMILIES.has(group.key)}<ScopeChip label="whole server" />{/if}
                    <!-- On a phone: the row header's name is the counter's name alone (a screen
                         reader repeats it on every cell); the title carries the description. -->
                    {#if descriptionsInline}<div class="stat-desc stat-desc-inline" aria-hidden="true">{entry.description}</div>{/if}
                  </th>
                  <td class="value-cell num" title={valueText.title ?? undefined}>{valueText.text}</td>
                  {#if showDelta}
                    <td class="value-cell num delta-cell" class:delta-pos={entry.delta !== null && entry.delta > 0} class:delta-neg={entry.delta !== null && entry.delta < 0}>
                      {entry.delta === null ? "—" : `${entry.delta > 0 ? "+" : ""}${formatCount(entry.delta)}`}
                    </td>
                  {/if}
                  {#if descriptionColumn}<td class="stat-desc">{entry.description}</td>{/if}
                </tr>
              {:else}
                <tr><td colspan={2 + (showDelta ? 1 : 0) + (descriptionColumn ? 1 : 0)} class="empty">No counter matches.</td></tr>
              {/each}
            </tbody>
          </table>
        </div>
      </details>
    {:else}
      <p class="empty">No counter matches.</p>
    {/each}
    </div>
  {/if}
</div>

<style>
  .toggle {
    color: var(--ps-text-secondary);
    user-select: none;
  }

  .count {
    font-size: var(--ps-font-size-sm);
  }

  /* Column minimums: 44rem keeps a name and its value together; with
     descriptions shown, 48rem keeps them to two or three lines. */
  .stat-groups {
    display: grid;
    grid-template-columns: repeat(auto-fit, minmax(min(100%, 44rem), 1fr));
    align-items: start;
    column-gap: var(--ps-space-lg);
  }

  .stat-groups-described {
    grid-template-columns: repeat(auto-fit, minmax(min(100%, 48rem), 1fr));
  }

  /* The value columns have one width in every table, so the "Value"
     header sits at the same place in each table of a column. */
  .stat-table {
    table-layout: fixed;
  }

  .value-col {
    width: var(--ps-value-column-width);
  }

  /* A phone keeps the room for the names; a value still fits in full. */
  @media (max-width: 640px) {
    .value-col {
      width: var(--ps-value-column-width-narrow);
    }
    /* With the change column on, the name keeps at least 100 px; on the
       narrowest phones the table scrolls sideways in its frame instead. */
    .stat-table-delta {
      min-width: calc(6.25rem + 2 * var(--ps-value-column-width-narrow));
    }
    /* "Change since opened" is wider than its column there: it wraps rather than being cut off. */
    .stat-table-delta :global(thead th) {
      white-space: normal;
    }
  }

  .stat-group {
    min-width: 0;
    margin-bottom: var(--ps-space-md);
  }

  .stat-group summary {
    cursor: pointer;
    padding: var(--ps-space-xs) var(--ps-space-sm);
    font-size: var(--ps-font-size-sm);
    font-weight: 600;
    color: var(--ps-text);
  }

  .stat-group-note {
    margin: var(--ps-space-xs) 0;
  }
  .stat-group-count {
    margin-left: var(--ps-space-xs);
    font-weight: 500;
    font-size: var(--ps-font-size-xs);
    color: var(--ps-text-secondary);
  }

  /* A sentence, not an identifier: the text face, not the name's mono. */
  /* Name | Value | Description: the sentence gets the room left of the figures. */
  .desc-col {
    width: 45%;
  }

  .stat-desc-inline {
    margin-top: 2px;
    font-weight: 400;
  }

  .stat-desc {
    text-align: left;
    font-family: var(--ps-font-family);
    font-size: var(--ps-font-size-xs);
    color: var(--ps-text-secondary);
  }

  .delta-pos {
    color: var(--ps-success-text);
  }

  .delta-neg {
    color: var(--ps-error);
  }

  .name-cell {
    font-family: var(--ps-font-mono);
    word-break: normal;
    overflow-wrap: break-word;
    cursor: help;
  }

  .value-cell {
    text-align: right;
    white-space: nowrap;
  }

  .empty {
    text-align: center;
    color: var(--ps-text-secondary);
    padding: var(--ps-space-xl);
  }

</style>

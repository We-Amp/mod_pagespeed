<!--
  SPDX-License-Identifier: Apache-2.0
  Copyright (c) 2024-2026 We-Amp B.V.
-->

<script lang="ts">
  // Rule packs: the module's rule-pack status -- the configuration, every
  // pack of the scope in load order, the rule_pack_* counters and the
  // bounded tail of the decision log -- read by ONE poll of the admin
  // handler's rule_packs leaf as JSON (rule-packs.ts). The server-rendered
  // page stays as the fallback and for scripts (?raw=1).
  //
  // Which pack's decision log is loaded is preset by the address's pack=.
  // The "Log of pack" select then changes it in place: the page stays
  // mounted, the select keeps the keyboard focus, the choice is written
  // into the address (view-address.ts) and the poller reads again. The
  // filters on the loaded tail run in the browser. On the whole-server
  // console the host lens narrows the tail's rows to one host.
  //
  // A pack file the server has not read yet reports state "none" with no
  // id: that is "still starting", never "no packs configured", and the page
  // asks again at its normal cadence.
  //
  // Every string below is configuration or log text (decision paths and
  // hosts are visitor-controlled): shown as text nodes, never as links.
  import { usePolling } from "$lib/api/polling.svelte";
  import { useConsole } from "$lib/api/context";
  import { router } from "$lib/router.svelte";
  import { activeLensHost } from "$lib/host-lens.svelte";
  import { TERMS } from "$lib/data/terms";
  import EmptyState from "$lib/EmptyState.svelte";
  import LoadError from "$lib/LoadError.svelte";
  import UnavailableCard from "$lib/UnavailableCard.svelte";
  import { isUnavailable } from "$lib/api/client";
  import PageHeader from "$lib/PageHeader.svelte";
  import RefreshNotice from "$lib/RefreshNotice.svelte";
  import { formatCount, formatLocalDateTime, localZoneText } from "$lib/utils/format";
  import { describeStat } from "$lib/data/stat-descriptions";
  import { serverPageHref } from "$lib/utils/nav";
  import type { RulePackDecisionRow } from "$lib/api/types";
  import { replaceViewParams } from "$lib/utils/view-address";
  import {
    NO_FILTERS,
    distinctValues,
    filterRows,
    ONE_SET_OF_COUNTERS,
    rulePacksLead,
    rulePacksView,
    tailPackOptions,
    tailStatusText,
    withQuery,
    type PackTone,
    type PackView,
    type RulePacksView,
  } from "$lib/utils/rule-packs";
  import { HIDDEN_QUERY_NOTE, queryValuesHidden } from "$lib/utils/public-reader";

  // A pack's state as a badge: a fill for the states that need a look.
  const BADGE: Record<PackTone, string> = {
    success: "badge-solid-ok",
    warning: "badge-solid-warning",
    error: "badge-solid-error",
    neutral: "",
  };

  const { api, scope, lens } = useConsole();

  const POLL_MS = 5000;
  // The tail's pack: preset by the address, then the select's; null: the
  // server's default (the first loaded pack).
  let requestedPack = $state(router.params.get("pack") || null);
  // The pack the select asked for, until a read for it has answered: while
  // that read fails, the table below still holds the earlier pack's log,
  // and the page says so.
  let pendingPack = $state<string | null>(null);

  let updatedAt = $state<number | null>(null);
  let queriesHidden = $state(false);
  // The default read's decisions (no pack chosen): the only read that is
  // evidence about unread pack files. A chosen pack's log holds no rows of the
  // others, so while one is chosen the last default read stands.
  let defaultRead: { rows: RulePackDecisionRow[]; limit: number } | null = null;
  const poll = usePolling(async () => {
    const asked = requestedPack;
    const raw = await api.getRulePacks(asked ?? undefined);
    if (asked === null) {
      const d = raw.decisions ?? {};
      defaultRead = { rows: Array.isArray(d.rows) ? d.rows : [], limit: typeof d.limit === "number" ? d.limit : 0 };
    }
    const view = rulePacksView(raw, asked === null ? undefined : (defaultRead ?? { rows: [], limit: 0 }));
    if (asked === requestedPack) pendingPack = null;
    queriesHidden = queryValuesHidden(raw);
    updatedAt = Date.now();
    return view;
  }, POLL_MS);

  let view = $derived<RulePacksView | null>(poll.data ?? null);
  // A per-host page of a server that keeps one set of counters shows the whole server's.
  let perHostOff = $derived(!scope.isGlobal && scope.config?.perHostStatistics === false);
  let lead = $derived(view ? rulePacksLead(view, scope.isGlobal, scope.config?.perHostStatistics) : null);

  // The counters as a table; zeros are hidden unless asked for.
  let hideZero = $state(true);
  let counterRows = $derived((view?.counters ?? []).filter((c) => !hideZero || c.value !== 0));
  let zeroCount = $derived((view?.counters ?? []).filter((c) => c.value === 0).length);

  // Filters of the loaded tail (client side).
  let actionFilter = $state("");
  let reasonFilter = $state("");
  let ruleFilter = $state("");
  let packFilter = $state("");

  let lensHost = $derived(activeLensHost(scope, lens));
  let tailRows = $derived(view?.log.rows ?? []);
  let shown = $derived(
    filterRows(tailRows, { ...NO_FILTERS, pack: packFilter, action: actionFilter, reason: reasonFilter, rule: ruleFilter, host: lensHost }),
  );
  let packChoices = $derived(distinctValues(tailRows, "pack_id"));
  let actionChoices = $derived(distinctValues(tailRows, "action"));
  let reasonChoices = $derived(distinctValues(tailRows, "reason"));
  let tailPacks = $derived(view ? tailPackOptions(view.packs, view.vhosts) : []);
  let tailNote = $derived(view ? tailStatusText(view.log.status, view.log.error) : null);
  // No decision log can exist: no rule pack file, or no LogDir.
  let noDecisionLog = $derived(view?.log.status === "no_pack_file" || view?.log.status === "log_dir_not_set");
  let filtering = $derived(packFilter !== "" || actionFilter !== "" || reasonFilter !== "" || ruleFilter.trim() !== "" || lensHost !== null);

  // The loaded tail's pack as the server resolved it (the default, or ?pack=).
  let tailPack = $derived(view?.log.pack ?? requestedPack);

  let serverPage = serverPageHref(api.basePath, "rule_packs");
  let rawHref = $derived(withQuery(serverPage, { raw: "1", pack: tailPack }));
  let pageHref = $derived(withQuery(serverPage, { pack: tailPack }));

  /** The select: another pack's decision log, in place. */
  function selectTailPack(id: string) {
    requestedPack = id === "" ? null : id;
    pendingPack = requestedPack;
    replaceViewParams({ pack: requestedPack });
    poll.invalidate();
  }

  /** A virtual host's "Show decisions": a navigation, so the page opens at its top with that pack's log. */
  function openTailPack(id: string) {
    router.navigate(`#/rule-packs?pack=${encodeURIComponent(id)}`);
  }

  function clearFilters() {
    packFilter = "";
    actionFilter = "";
    reasonFilter = "";
    ruleFilter = "";
  }

  /** A decision's time in the reader's time zone, as on Logs; the UTC time is its title. */
  function timeOf(iso: string | null | undefined): string {
    const ms = iso ? Date.parse(iso) : NaN;
    return Number.isFinite(ms) ? formatLocalDateTime(ms) : iso || "—";
  }
  /** The zone of the times shown, at the newest decision (summer and winter time differ). */
  function zoneOf(iso: string | null | undefined): string {
    const ms = iso ? Date.parse(iso) : NaN;
    return localZoneText(Number.isFinite(ms) ? ms : Date.now());
  }

  /** A pack's state in words, with the newest decision the log shows for an unread file. */
  function explainOf(pack: PackView): string {
    const latest = pack.evidence?.latestAt ? ` Latest decision ${timeOf(pack.evidence.latestAt)}.` : "";
    return `${pack.state.explain}${latest}`;
  }

  /** A decision's pack and version: "edge-seo@0.1.0". */
  const packOf = (row: { pack_id?: string; pack_version?: string }): string =>
    `${row.pack_id ?? ""}${row.pack_version ? `@${row.pack_version}` : ""}`;
  /** The one value every row shown has, or null: shown once above the table in place of a column. */
  function sharedValue(values: string[]): string | null {
    if (values.length < 2) return null;
    const first = values[0]!;
    return first !== "" && values.every((v) => v === first) ? first : null;
  }
  let sharedHost = $derived(sharedValue(shown.map((r) => r.host ?? "")));
  let sharedPack = $derived(sharedValue(shown.map(packOf)));
  let sharedText = $derived(
    sharedHost !== null && sharedPack !== null
      ? `Every decision shown is for host ${sharedHost}, by pack ${sharedPack}.`
      : sharedHost !== null
        ? `Every decision shown is for host ${sharedHost}.`
        : `Every decision shown is by pack ${sharedPack ?? ""}.`,
  );
</script>

<div class="page">
  <PageHeader
    title="Rule packs"
    subtitle="A rule pack is a JSON file of rules for the head of your HTML pages. The packs this server loaded and what they decided."
    {updatedAt}
    refresh={{
      autoRefresh: poll.autoRefresh,
      intervalMs: POLL_MS,
      onToggle: () => (poll.autoRefresh ? poll.stop() : poll.start()),
      onRefresh: () => poll.refresh(),
    }}
  >
  </PageHeader>

  <p class="note" data-testid="rp-scope-note">
    {#if scope.isGlobal}
      The rule packs of the whole-server configuration, and the decisions every host logged.
    {:else}
      The rule packs of this host{scope.host ? ` (${scope.host})` : ""}, and the decisions it logged.
    {/if}
    <a href={pageHref} data-testid="rp-server-page">Server page</a>
  </p>

  {#if poll.loading}
    <p class="loading">Loading the rule packs…</p>
  {:else if isUnavailable(poll.error)}
    <UnavailableCard testid="rule-packs-unavailable" />
  {:else if poll.error && view === null}
    <LoadError error={poll.error} noun="the rule packs" onretry={() => poll.refresh()} />
  {:else if view !== null}
    <RefreshNotice error={poll.error} {updatedAt} nextAt={poll.nextAt} />

    {#if lead}
      <div class="rp-lead" data-testid="rp-lead">
        <p class="lead-line" data-testid="rp-lead-configured">{lead.configured}</p>
        {#if lead.effect}<p class="lead-effect" data-testid="rp-lead-effect">{lead.effect}</p>{/if}
      </div>
    {/if}

    <section class="block" aria-labelledby="rp-config-heading" data-testid="rp-config">
      <h2 class="section-title" id="rp-config-heading">{scope.isGlobal ? "Whole-server configuration" : "Configuration"}</h2>
      <div class="info-grid card">
        <div class="info-item">
          <span class="metric-label">Rule pack filter</span>
          <span class="metric-value" data-testid="rp-filter-enabled">{view.filterEnabled ? "on" : "off"}</span>
        </div>
        <div class="info-item">
          <span class="metric-label">RulePackMode</span>
          <span class="metric-value mono" data-testid="rp-mode">{view.mode || "—"}</span>
        </div>
        <div class="info-item">
          <span class="metric-label">RulePackRequireSigned</span>
          <span class="metric-value" data-testid="rp-require-signed">{view.requireSigned ? "on" : "off"}</span>
        </div>
        <div class="info-item info-wide">
          <span class="metric-label">RulePackFile (load order)</span>
          {#if view.files.length === 0}
            <span class="metric-value" data-testid="rp-files">none</span>
          {:else}
            <ol class="files" data-testid="rp-files">
              {#each view.files as file, i (i)}
                <li class="mono">{file}</li>
              {/each}
            </ol>
          {/if}
        </div>
      </div>
    </section>

    <section class="block" aria-labelledby="rp-packs-heading" data-testid="rp-packs">
      <h2 class="section-title" id="rp-packs-heading">Packs</h2>
      {#if view.vhosts.length > 0 && view.packs.length === 0}
        <p class="notice source-note" data-testid="rp-per-vhost-only">
          No rule pack is configured for the whole server; {view.vhosts.length === 1 ? "one host configures its own" : `${view.vhosts.length} hosts configure their own`}, listed below.
        </p>
      {:else if view.noneConfigured}
        <EmptyState
          testid="rp-none-configured"
          title="No rule pack is configured"
          detail={view.filterEnabled
            ? "RulePackFile is not set, so the rule pack filter has nothing to apply."
            : "RulePackFile is not set. Set it to a pack file and enable the rule pack filter to use rule packs."}
        />
      {:else if view.notLoadedYet && view.notLoadedYetInUse}
        <p class="note" data-testid="rp-read-by-others">
          The process of the web server that answered this page has not read the pack file yet; today's decision log
          holds decisions of the pack by other processes. Its details appear once this process reads it too.
        </p>
      {:else if view.notLoadedYet}
        <p class="notice source-note" data-testid="rp-not-loaded-yet">
          The process of the web server that answered this page has not read its rule pack
          {view.files.length === 1 ? "file" : "files"} yet. The packs appear here once it has; the page asks again every
          few seconds.
        </p>
      {/if}
      {#if view.overlapWarnings.length > 0}
        <ul class="notice notice-warning warnings" data-testid="rp-overlap-warnings" aria-label="Overlap warnings">
          {#each view.overlapWarnings as warning, i (i)}
            <li>{warning}</li>
          {/each}
        </ul>
      {/if}
      {#if view.packs.length > 0}
        <ol class="pack-list">
          {#each view.packs as pack, i (i)}
            <li class="card pack-card" data-testid="rp-pack" data-state={pack.rawState} data-pack-id={pack.id ?? ""}>
              <div class="pack-head">
                <span class="pack-pos">#{pack.position + 1}</span>
                <span class="pack-id mono">{pack.id ?? pack.evidence?.id ?? "(id not known yet)"}</span>
                {#if pack.version ?? pack.evidence?.version}<span class="pack-version mono">{pack.version ?? pack.evidence?.version}</span>{/if}
                <span class="badge state-badge {BADGE[pack.state.tone]}" title={pack.state.explain}>{pack.state.label}</span>
              </div>
              <p class="pack-file mono">{pack.file}</p>
              {#if pack.state.explain && (pack.state.tone !== "success" || pack.evidence)}
                <p class="pack-explain">{explainOf(pack)}</p>
              {/if}
              {#if pack.lastError}
                <p class="notice notice-error pack-error" data-testid="rp-pack-error">Last error: {pack.lastError}</p>
              {/if}
              {#if pack.warnings.length > 0}
                <ul class="notice notice-warning warnings" data-testid="rp-pack-warnings" aria-label="Warnings for {pack.id ?? pack.file}">
                  {#each pack.warnings as warning, w (w)}
                    <li>{warning}</li>
                  {/each}
                </ul>
              {/if}
              {#if !pack.evidence}
              <table class="data-inline facts">
                <tbody>
                  <tr><th scope="row">Publisher</th><td>{pack.publisher ?? "—"}</td></tr>
                  <tr><th scope="row">Signature</th><td>{pack.keyId ? `verified with key ${pack.keyId}` : "not verified"}</td></tr>
                  <tr><th scope="row">SHA-256</th><td class="mono">{pack.sha256 ?? "—"}</td></tr>
                  <tr><th scope="row">Last event</th><td title={pack.lastEventAt ?? undefined}>{timeOf(pack.lastEventAt)}</td></tr>
                  {#if pack.license}
                    <tr>
                      <th scope="row">Licence</th>
                      <td data-testid="rp-license">
                        {pack.license.label || "—"}{pack.license.expires ? `, expires ${pack.license.expires}` : ""}{pack.license.terms ? `; ${pack.license.terms}` : ""}
                      </td>
                    </tr>
                  {/if}
                </tbody>
              </table>
              {/if}
            </li>
          {/each}
        </ol>
      {/if}
    </section>

    {#if view.vhosts.length > 0}
      <section class="block" aria-labelledby="rp-vhosts-heading" data-testid="rp-vhosts">
        <h2 class="section-title" id="rp-vhosts-heading">Hosts</h2>
        <ul class="vhost-list">
          {#each view.vhosts as vhost, v (v)}
            <li class="card pack-card" data-testid="rp-vhost" data-host={vhost.host}>
              <div class="pack-head">
                <span class="pack-id mono">{vhost.host}</span>
                <span class="pack-version mono">{vhost.mode || "—"}</span>
                <span class="badge state-badge {vhost.filterEnabled ? BADGE.success : ''}">filter {vhost.filterEnabled ? "on" : "off"}</span>
                {#if vhost.requireSigned}<span class="badge state-badge">signed packs only</span>{/if}
              </div>
              <ul class="vhost-packs">
                {#each vhost.packs as pack, i (i)}
                  <li data-testid="rp-vhost-pack" data-state={pack.rawState} data-pack-id={pack.id ?? pack.evidence?.id ?? ""}>
                    <span class="pack-id mono">{pack.id ?? pack.evidence?.id ?? "(id not known yet)"}</span>
                    {#if pack.version ?? pack.evidence?.version}<span class="pack-version mono">{pack.version ?? pack.evidence?.version}</span>{/if}
                    <span class="badge state-badge {BADGE[pack.state.tone]}" title={pack.state.explain}>{pack.state.label}</span>
                    <span class="mono pack-file">{pack.file}</span>
                    {#if (pack.id ?? pack.evidence?.id ?? null) !== null}
                      <button type="button" class="btn btn-secondary" onclick={() => openTailPack(pack.id ?? pack.evidence?.id ?? "")} data-testid="rp-vhost-log">Show decisions</button>
                    {/if}
                    {#if pack.rawState === "none" && pack.id === null}
                      <p class="pack-explain vhost-explain" data-testid="rp-vhost-pack-explain">{explainOf(pack)}</p>
                    {/if}
                    {#if pack.lastError}<p class="notice notice-error pack-error">Last error: {pack.lastError}</p>{/if}
                  </li>
                {/each}
              </ul>
            </li>
          {/each}
        </ul>
      </section>
    {/if}

    <section class="block" aria-labelledby="rp-counters-heading" data-testid="rp-counters">
      <h2 class="section-title" id="rp-counters-heading">Counters</h2>
      {#if view.counters === null}
        <p class="muted">This server reports no rule pack counters.</p>
      {:else}
        <p class="note" data-testid="rp-counters-note">
          {scope.isGlobal ? "For the whole server" : perHostOff ? `For the whole server (${ONE_SET_OF_COUNTERS})` : "For this host"}, since the web server started or reloaded; all packs together. The decision
          log below breaks decisions down per pack.
        </p>
        <label class="field-label hide-zero">
          <input type="checkbox" bind:checked={hideZero} data-testid="rp-hide-zero" />
          Hide zero values{zeroCount > 0 ? ` (${formatCount(zeroCount)})` : ""}
        </label>
        {#if counterRows.length === 0}
          <p class="muted" data-testid="rp-counters-all-zero">Every rule pack counter is 0.</p>
        {:else}
          <!-- svelte-ignore a11y_no_noninteractive_tabindex -->
          <div class="table-frame" role="region" aria-label="Rule pack counters" tabindex="0">
            <table class="data counters-table" data-testid="rp-counters-table">
              <thead>
                <tr><th scope="col">Counter</th><th scope="col" class="num">Value</th></tr>
              </thead>
              <tbody>
                {#each counterRows as counter (counter.name)}
                  <tr data-testid="rp-counter" data-counter={counter.name}>
                    <th scope="row" class="counter-name">
                      <span class="mono">{counter.name.replace(/^rule_pack_/, "")}</span>
                      <span class="counter-desc">{describeStat(counter.name)}</span>
                    </th>
                    <td class="num">{formatCount(counter.value)}</td>
                  </tr>
                {/each}
              </tbody>
            </table>
          </div>
        {/if}
      {/if}
    </section>

    <section class="block" aria-labelledby="rp-tail-heading" data-testid="rp-tail">
      <h2 class="section-title" id="rp-tail-heading">Decisions</h2>
      <!-- Without a pack file or a LogDir there is no log: the note below says why, with no heading for one. -->
      {#if !noDecisionLog}
        <p class="note" data-testid="rp-tail-lead">
          <!-- The log file is kept per UTC day; the times in the table are the reader's own. -->
          {#if view.log.date}The latest decisions in the log of {view.log.date} (a day in UTC; times below in your time zone), newest first{:else}The latest decisions, newest first{/if}{view.log.limit > 0 ? `, at most ${formatCount(view.log.limit)}` : ""}.
          <a href={rawHref} data-testid="rp-raw-log">Raw log</a>
        </p>
      {/if}
      {#if queriesHidden && tailRows.length > 0}
        <p class="note" data-testid="rp-query-hidden">{HIDDEN_QUERY_NOTE}</p>
      {/if}
      {#if tailNote}
        <p class="notice source-note" data-testid="rp-tail-note">{tailNote}</p>
      {/if}
      {#if poll.error && pendingPack !== null && pendingPack !== tailPack}
        <p class="notice source-note" data-testid="rp-tail-pending">
          The log of pack {pendingPack} has not been read yet; the decisions below are still those of
          {tailPack ?? "the first pack"}.
        </p>
      {/if}
      <div class="controls control-row">
        {#if tailPacks.length > 1}
          <label class="control-group field-label" data-testid="rp-tail-pack">
            Log of pack
            <select
              class="field"
              value={tailPack ?? ""}
              onchange={(e) => selectTailPack(e.currentTarget.value)}
            >
              {#each tailPacks as id (id)}
                <option value={id}>{id}</option>
              {/each}
            </select>
          </label>
        {/if}
        <!-- Filters over an empty log have nothing to choose from: shown once a decision is read. -->
        {#if tailRows.length > 0}
        <label class="control-group field-label">
          Pack
          <select class="field" bind:value={packFilter} data-testid="rp-filter-pack">
            <option value="">All</option>
            {#each packChoices as id (id)}<option value={id}>{id}</option>{/each}
          </select>
        </label>
        <label class="control-group field-label">
          Action
          <select class="field" bind:value={actionFilter} data-testid="rp-filter-action">
            <option value="">All</option>
            {#each actionChoices as a (a)}<option value={a}>{a}</option>{/each}
          </select>
        </label>
        <label class="control-group field-label">
          Reason
          <select class="field" bind:value={reasonFilter} data-testid="rp-filter-reason">
            <option value="">All</option>
            {#each reasonChoices as r (r)}<option value={r}>{r}</option>{/each}
          </select>
        </label>
        <div class="control-group">
          <input
            class="field field-search"
            type="search"
            placeholder="Filter by rule"
            aria-label="Filter by rule"
            data-testid="rp-filter-rule"
            bind:value={ruleFilter}
          />
          <span class="count field-text" data-testid="rp-count">Showing {formatCount(shown.length)} of the {formatCount(tailRows.length)} read from the log</span>
          {#if filtering}
            <button type="button" class="btn btn-secondary" onclick={clearFilters} data-testid="rp-clear">Clear filters</button>
          {/if}
        </div>
        {/if}
      </div>
      {#if lensHost !== null}
        <p class="note" data-testid="rp-lens">{TERMS.hostFilter}: decisions for {lensHost}.</p>
      {/if}

      {#if tailRows.length === 0 && tailNote === null}
        <EmptyState testid="rp-tail-empty" title="No decisions logged yet" detail="Decisions appear here as pages are evaluated against the loaded packs." />
      {:else if tailRows.length > 0 && shown.length === 0}
        <EmptyState testid="rp-tail-none-match" title="No decisions match the filters" />
      {:else if shown.length > 0}
        {#if sharedHost !== null || sharedPack !== null}
          <p class="note shared" data-testid="rp-shared">
            {sharedText}
          </p>
        {/if}
        <!-- A table that may scroll sideways is a named region that takes keyboard focus (WCAG 2.1.1). -->
        <!-- svelte-ignore a11y_no_noninteractive_tabindex -->
        <div class="table-frame decisions-frame" role="region" aria-label="Decision log" tabindex="0">
          <table class="data decisions" data-testid="rp-decisions">
            <thead>
              <tr>
                <th scope="col">Time ({zoneOf(shown[0]?.at)})</th>
                <th scope="col">Rule</th>
                <th scope="col">Action</th>
                <th scope="col">Reason</th>
                <th scope="col">Path</th>
                {#if sharedHost === null}<th scope="col">Host</th>{/if}
                {#if sharedPack === null}<th scope="col">Pack</th>{/if}
              </tr>
            </thead>
            <tbody>
              {#each shown as row, i (i)}
                <tr data-testid="rp-decision">
                  <td class="mono nowrap" data-label="Time" title={row.at ?? undefined}>{timeOf(row.at)}</td>
                  <td class="mono" data-label="Rule">{row.rule ?? ""}</td>
                  <td class="nowrap" data-label="Action">{row.action ?? ""}</td>
                  <td data-label="Reason">{row.reason ?? ""}{row.defect ? ` (${row.defect})` : ""}{row.claimed_by ? ` by ${row.claimed_by}` : ""}</td>
                  <td class="mono wrap" data-label="Path">{row.path ?? ""}</td>
                  {#if sharedHost === null}<td class="mono wrap" data-label="Host">{row.host ?? ""}</td>{/if}
                  {#if sharedPack === null}<td class="mono" data-label="Pack">{packOf(row)}</td>{/if}
                </tr>
              {/each}
            </tbody>
          </table>
        </div>
      {/if}
    </section>
  {/if}
</div>

<style>
  .source-note,
  .warnings,
  .pack-error {
    margin: 0 0 var(--ps-space-sm);
  }

  .warnings {
    padding-left: 1.6em;
  }

  .block {
    margin-bottom: var(--ps-space-xl);
  }

  .mono {
    font-family: var(--ps-font-mono);
  }

  /* A long path or host wraps in place, so the whole value is on screen. */
  .decisions td.wrap {
    white-space: normal;
    overflow-wrap: anywhere;
    min-width: 8rem;
  }

  .decisions td {
    vertical-align: top;
  }

  .shared {
    margin: 0 0 var(--ps-space-sm);
    overflow-wrap: anywhere;
  }

  /* Below 900 px each decision is a card of label and value: no column is
     off-screen. The header is clipped, not removed, so the columns stay in
     the accessibility tree. */
  @media (max-width: 900px) {
    .decisions-frame {
      border: none;
      overflow: visible;
    }
    .decisions {
      width: 100%;
    }
    .decisions thead {
      position: absolute;
      width: 1px;
      height: 1px;
      overflow: hidden;
      clip: rect(0 0 0 0);
    }
    .decisions tbody tr:nth-child(n) {
      display: block;
      border: 1px solid var(--ps-border);
      border-radius: var(--ps-border-radius);
      margin-bottom: var(--ps-space-sm);
      background: var(--ps-surface);
    }
    .decisions td {
      display: flex;
      justify-content: space-between;
      align-items: baseline;
      gap: var(--ps-space-md);
      border-bottom: 1px solid var(--ps-border-light);
      white-space: normal;
      overflow-wrap: anywhere;
      text-align: right;
    }
    .decisions td::before {
      content: attr(data-label);
      font-family: var(--ps-font-family);
      font-weight: 500;
      color: var(--ps-text-secondary);
      text-align: left;
      flex: none;
    }
    .decisions tr td:last-child {
      border-bottom: none;
    }
  }

  .info-wide {
    flex-basis: 100%;
  }

  .files {
    margin: 0;
    padding-left: 1.4em;
    font-size: var(--ps-font-size-sm);
    overflow-wrap: anywhere;
  }

  .pack-list {
    list-style: none;
    margin: 0;
    padding: 0;
    display: grid;
    grid-template-columns: repeat(auto-fit, minmax(min(100%, var(--ps-card-max)), 1fr));
    gap: var(--ps-space-md);
  }

  .pack-head {
    display: flex;
    flex-wrap: wrap;
    align-items: center;
    gap: var(--ps-space-sm);
  }

  .pack-pos {
    color: var(--ps-text-secondary);
    font-size: var(--ps-font-size-sm);
  }

  .pack-id {
    font-weight: 700;
    overflow-wrap: anywhere;
  }

  .pack-version {
    color: var(--ps-text-secondary);
    font-size: var(--ps-font-size-sm);
  }

  .pack-file {
    margin: var(--ps-space-xs) 0;
    font-size: var(--ps-font-size-xs);
    color: var(--ps-text-secondary);
    overflow-wrap: anywhere;
  }

  .pack-explain {
    margin: 0 0 var(--ps-space-xs);
    font-size: var(--ps-font-size-sm);
    color: var(--ps-text-secondary);
  }

  /* In a pack's head the state sits at the far end. */
  .pack-head .state-badge {
    margin-left: auto;
  }

  .facts {
    margin: var(--ps-space-sm) 0 0;
  }

  .facts th {
    color: var(--ps-text-secondary);
    white-space: nowrap;
  }

  /* A digest or a licence's terms wrap inside the card. */
  .facts td {
    white-space: normal;
    overflow-wrap: anywhere;
  }

  .rp-lead {
    margin: var(--ps-space-md) 0 var(--ps-space-lg);
  }

  .lead-line {
    margin: 0 0 var(--ps-space-xs);
    font-size: var(--ps-font-size-lg, 1.125rem);
  }

  .lead-effect {
    margin: 0;
  }

  .hide-zero {
    display: inline-flex;
    align-items: center;
    gap: var(--ps-space-xs);
    margin-bottom: var(--ps-space-sm);
  }

  .counter-name {
    font-weight: 400;
    white-space: normal;
  }

  .counter-name .mono {
    font-weight: 600;
    overflow-wrap: anywhere;
  }

  .counter-desc {
    display: block;
    color: var(--ps-text-secondary);
    font-size: var(--ps-font-size-sm);
  }

  .counters-table td.num {
    vertical-align: top;
  }

  .vhost-explain {
    flex-basis: 100%;
  }

  .controls {
    margin-bottom: var(--ps-space-md);
    padding: var(--ps-space-sm) var(--ps-space-md);
    background: var(--ps-bg-secondary);
    border: 1px solid var(--ps-border-light);
    border-radius: var(--ps-border-radius);
  }

  .count {
    font-size: var(--ps-font-size-xs);
  }

  .nowrap {
    white-space: nowrap;
  }

  .wrap {
    overflow-wrap: anywhere;
  }

  .vhost-list,
  .vhost-packs {
    list-style: none;
    margin: 0;
    padding: 0;
  }

  .vhost-list {
    display: grid;
    gap: var(--ps-space-md);
  }

  .vhost-packs li {
    display: flex;
    flex-wrap: wrap;
    align-items: center;
    gap: var(--ps-space-sm);
    padding: var(--ps-space-xs) 0;
  }
</style>

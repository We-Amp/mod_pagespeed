<!--
  SPDX-License-Identifier: Apache-2.0
  Copyright (c) 2024-2026 We-Amp B.V.
-->

<script lang="ts">
  import { wholeServerReach } from "$lib/whole-server-reach.svelte";
  import { openHref } from "$lib/utils/whole-server-reach";
  // URL Detail: the answer to "what happened to this URL?" (path + host +
  // scheme), on every console. Hidden route, reached from "Inspect a URL"
  // on Overview and URLs, from the URLs list, a log line and the Cache
  // lookup. The answer has two halves:
  // - the optimizer's (whole-server console): the entry's variants, their
  //   sizes/quality/freshness and image previews, or that it holds nothing,
  //   and a cooldown;
  // - the module's (every console): its cache lookup, a link to the log
  //   entries that name the URL, and the usual reasons a URL is not
  //   optimized.
  // A per-host console shows the module's half as the answer and says in
  // one line what the whole-server console adds.
  //
  // One composite poller (health for the version floor, the entry's
  // alternates, the cooldown list and the module's lookup; the logs are
  // linked, never read here);
  // allSettled never rejects, so a failed leaf shows its explanation
  // instead of a stale-data notice — with one exception: a busy (429)
  // alternates answer is rethrown so the poller's busy rule keeps the last
  // view (the table and the previews stay) instead of blanking the page
  // until the next poll.
  import { usePolling } from "$lib/api/polling.svelte";
  import { isBusyAnswer } from "$lib/api/poller";
  import { useConsole } from "$lib/api/context";
  import { router } from "$lib/router.svelte";
  import { ApiError, isUnavailable } from "$lib/api/client";
  import { HIDDEN_ENTRY_NOTE, isHiddenFromPublic } from "$lib/utils/public-reader";
  import UnavailableCard from "$lib/UnavailableCard.svelte";
  import LoadError from "$lib/LoadError.svelte";
  import InspectUrlForm from "$lib/InspectUrlForm.svelte";
  import PageHeader from "$lib/PageHeader.svelte";
  import SortableHeader from "$lib/SortableHeader.svelte";
  import FormatBadge from "$lib/FormatBadge.svelte";
  import QualityBadge from "$lib/QualityBadge.svelte";
  import ContentClassBadge from "$lib/ContentClassBadge.svelte";
  import QueuedImage from "$lib/QueuedImage.svelte";
  import ImageDiff from "$lib/ImageDiff.svelte";
  import {
    errorCode,
    isDaemonUnavailable,
    normalizeCooldowns,
    optimizerAbsence,
    optimizerUnavailableNote,
    wholeServerConsoleOnlyError,
  } from "$lib/utils/daemon";
  import { formatBytes, formatCount, formatIsoTitle, formatLocalDateTime, formatName, formatSpan } from "$lib/utils/format";
  import { configAnswered, knownPerVhostScope, scopeSettled } from "$lib/utils/config-scope";
  import { purgeOffered } from "$lib/utils/purge-block";
  import { moduleCountsWholeServer } from "$lib/utils/scope-chip";
  import { MIN_OPTIMIZER_VERSION, optimizerFloor } from "$lib/utils/overview";
  import { computeUrlStatus, partialMissing } from "$lib/utils/url-status";
  import { findMatchingOriginal } from "$lib/utils/quality";
  import { createLimiter, PREVIEW_CONCURRENCY } from "$lib/utils/image-queue";
  import type { DiffMode } from "$lib/utils/image-diff";
  import { URL_LIST_SUMMARY, detailHref, displayUrl, globalConsoleHref, isFromIndex, parseDetailKey } from "$lib/utils/urls-api";
  import {
    CHECK_READ,
    COUNTERS_NONE,
    cacheHolds,
    checkCommand,
    clientSentence,
    counterReasons,
    countersNote,
    hostConsoleHref,
    LOOKUP_AGENTS,
    lookupUserAgent,
    REWRITTEN_ONLY,
    isPageUrl,
    holdsStoredPage,
    pageCheckLinks,
    pageFixSnippets,
    cooldownFor,
    cooldownText,
    smallerText,
    lookupIsFinal,
    lookupRefused,
    logsHrefFor,
    moduleLookup,
    urlReasons,
    urlVerdict,
    visualQualityText,
    wayBack,
    wholeServerLine,
  } from "$lib/utils/url-inspect";
  import type { CacheEntryResponse, DaemonAlternatesResponse } from "$lib/api/types";
  import type { LookupAs, RecordAccess } from "$lib/utils/url-inspect";
  import { reasonHref } from "$lib/utils/not-optimized";
  import CopyButton from "$lib/CopyButton.svelte";
  import { urlAnswerText } from "$lib/utils/share-text";
  import SnippetBlock from "$lib/SnippetBlock.svelte";
  import { resolveSite, stashUrlBack, takeUrlBack, withSite } from "$lib/utils/site-resolve";
  import { reportsHtmlCache } from "$lib/utils/cache-answered";
  import {
    DEFAULT_VARIANT_SORT,
    nextVariantSortState,
    originalContentId,
    previewable,
    sentinelLabel,
    sortVariantRows,
    statusLabel,
    toVariantRows,
    type VariantRow,
    type VariantSortState,
  } from "$lib/utils/url-detail";

  const { api, scope } = useConsole();
  const key = parseDetailKey(router.params);
  const shown = key === null ? "" : displayUrl(key);
  /** The Cache page's Purge view with this URL in its field. */
  const purgeHref = (url: string) => `#/caches?view=purge&url=${encodeURIComponent(url)}`;
  // The link to purge only where the Purge view offers it: purging on, not blocked, and not a public console.
  // Read once; until it answers, or if it fails, no link.
  let purgeOn = $state(false);
  if (shown !== "") {
    Promise.all([api.getCacheStructure(), configAnswered(scope)]).then(
      ([s]) => (purgeOn = purgeOffered(s, false)),
      () => (purgeOn = false),
    );
  }
  // Where the reader came from, as it was when this page opened; kept in
  // this history entry, so returning here with Back keeps the same way back.
  // A page that just added the site to its own address (below) handed the
  // way back over in session storage: that rewrite started a fresh state.
  const handedBack = takeUrlBack();
  const cameFrom: string = history.state?.urlBack ?? handedBack ?? router.previous;
  history.replaceState({ ...history.state, urlBack: cameFrom }, "");
  let back = $derived(wayBack(cameFrom, scope.isGlobal));
  // Every content-leaf image on this page (previews and the diff) loads
  // through this one limiter: never more than the module's two slots.
  const previewLimiter = createLimiter(PREVIEW_CONCURRENCY);

  let sort = $state<VariantSortState>(DEFAULT_VARIANT_SORT);
  let updatedAt = $state<number | null>(null);
  // "W×H" per variant id, measured on load (the daemon exposes byte
  // sizes, not pixel dimensions).
  let dims = $state<Record<string, string>>({});

  // Per-read bookkeeping, kept by the fetcher itself (never an $effect):
  // - a real refusal of the optimizer's record (403 before /config settled
  //   the scope, or the leaf turned off) is final for this page's lifetime:
  //   later reads settle that slot locally, and the module's half keeps
  //   refreshing;
  // - the module runs one cache lookup at a time: a busy answer keeps the
  //   last one, and an answer that cannot change (an original URL, another
  //   host's URL, which is a refusal) is not asked for again.
  let optimizerRefusal: Error | null = null;
  // A pasted address without a site that the optimizer does not hold may
  // be stored under the host's site (a cache partitioned by site). One row
  // of the URL index for the host names that site: with it, the page
  // rewrites its own address and mounts again with the sited key. Only an
  // unsited key on the whole-server console asks, so this cannot loop. A
  // busy index (one read at a time on the server) does not hold the page:
  // the sources are read under the key as given and shown, and the index
  // is asked again every few seconds in the background, five times at
  // most, never read as "no record"; a failed read is "could not check" at
  // once. Refresh asks again after either.
  const SITE_TRIES = 5;
  const SITE_RETRY_MS = 3_000;
  let siteTries = 0;
  // The site was found: the page is moving to the sited address.
  let moving = false;
  // The sources were read under the key as given while the site was unsettled.
  let readUnsited = false;
  let siteCheck = $state<"checking" | "unresolved" | "could-not-check" | "complete" | null>(null);
  // The key came from the URL index's own row for this URL: the list link
  // marks its address, so the fact holds across a reload and in a shared
  // link. An address the console completed from the host has no marker.
  const listed = key !== null && isFromIndex(router.params);

  async function checkSite(sitelessKey: NonNullable<typeof key>): Promise<void> {
    if (siteCheck === "unresolved" || siteCheck === "could-not-check" || siteCheck === "complete") return;
    const resolution = await resolveSite(sitelessKey, (host) => api.daemonCacheUrls(0, 1, host));
    if (resolution.kind === "site") {
      const sited = detailHref(withSite(sitelessKey, resolution));
      stashUrlBack(cameFrom);
      siteCheck = "checking";
      moving = true;
      location.replace(`${location.pathname}${location.search}${sited}`);
      return;
    }
    if (resolution.kind === "busy") {
      siteTries += 1;
      siteCheck = siteTries >= SITE_TRIES ? "could-not-check" : "checking";
      return;
    }
    // The host's rows carry no site: the cache is not partitioned, the key
    // was complete. No row for the host: unresolved. A read that failed
    // says nothing about the index.
    siteCheck = resolution.kind === "unpartitioned" ? "complete" : resolution.kind === "none" ? "unresolved" : "could-not-check";
  }

  // The optimizer answered "no record" for this key: the next poll keeps
  // that answer rather than asking again (a miss is a 404 on every poll),
  // the one after asks again, so a kept miss is at most a minute old.
  // Refresh and a new "Look up as" ask at once. A miss is never kept for a
  // key the URL index listed (a record is expected there), and it is
  // dropped, and the record asked for in the same poll, as soon as another
  // read shows the URL moved: a cooldown entry for it, or a current result
  // in the module's lookup.
  let noRecord: Error | null = null;
  // When the kept miss was asked (epoch ms), shown beside the verdict.
  let noRecordAt = $state<number | null>(null);
  let missKept = $state(false);
  let keptPolls = 0;
  const KEEP_MISS_POLLS = 1;

  function forgetMiss() {
    noRecord = null;
    noRecordAt = null;
    keptPolls = 0;
  }

  /** Refresh: after "could not check", the index is asked again; after "no record", the record. */
  function refresh() {
    forgetMiss();
    readUnsited = false;
    if (siteCheck === "could-not-check") {
      siteTries = 0;
      siteCheck = "checking";
    }
    return poll.refresh();
  }
  // "Look up as": the client the module's lookup asks as. A change asks again at once.
  let lookAs = $state<LookupAs>("desktop");
  let customAgent = $state("");
  let askedAgent: string | undefined = lookupUserAgent("desktop", "");
  function lookUpAs() {
    askedAgent = lookupUserAgent(lookAs, customAgent);
    forgetMiss();
    lastLookup = undefined;
    finalLookup = undefined;
    return poll.refresh();
  }
  let lastLookup: PromiseSettledResult<CacheEntryResponse> | undefined;
  let finalLookup: PromiseSettledResult<CacheEntryResponse> | undefined;

  // Every 30 s: the module's lookup is a costly read, and a URL's record changes slowly.
  const POLL_MS = 30_000;

  /** The site of an unsited key on the whole-server console is settled before anything else is read. */
  function siteUnsettled(k: NonNullable<typeof key>): boolean {
    return k.site === undefined && scope.isGlobal && siteCheck !== "unresolved" && siteCheck !== "could-not-check" && siteCheck !== "complete";
  }

  type DetailData = Awaited<ReturnType<typeof readAll>>;
  const poll = usePolling(
    (): Promise<DetailData | null> => {
      if (key === null) return Promise.resolve(null);
      // A pasted address may be stored under its host's site: the URL index
      // names it first, so the page reads each source once, under the key it
      // ends on. A key that moves to its sited address mounts again; a busy
      // index is asked again at the next poll.
      if (siteUnsettled(key)) {
        const k = key;
        return checkSite(k).then(() => {
          if (moving) return null;
          // Busy: show what the key as given reads, and ask the index again soon.
          poll.setIntervalMs(siteCheck === "checking" ? SITE_RETRY_MS : POLL_MS);
          if (readUnsited && poll.data) return poll.data;
          if (siteCheck === "checking") readUnsited = true;
          return readAll(k);
        });
      }
      return readAll(key);
    },
    POLL_MS,
  );

  /** The module's lookup in words, for this URL's host as this console could ask. */
  const lookupOf = (settled: PromiseSettledResult<CacheEntryResponse> | undefined) =>
    moduleLookup(settled, { isGlobal: scope.isGlobal, consoleHost: window.location.hostname, urlHost: key?.host ?? "" });

  /** One read of every source for this key. */
  async function readAll(key: NonNullable<ReturnType<typeof parseDetailKey>>) {
    // The optimizer's record and its cooldown list are whole-server only
    // (403 whole_server_console_only on a per-vhost console). Wait for
    // /config to settle the scope (scopeSettled, capped) so a per-host
    // console never asks; once it has, skip the requests and settle the
    // slots locally.
    await scopeSettled(scope);
    const perVhost = knownPerVhostScope(scope.config, scope.isGlobal);
    const refusal = optimizerRefusal ?? (perVhost ? wholeServerConsoleOnlyError() : null);
    // A kept miss stands in for one poll; the next asks again.
    if (noRecord !== null && keptPolls >= KEEP_MISS_POLLS) forgetMiss();
    const kept = refusal === null ? noRecord : null;
    if (kept !== null) keptPolls += 1;
    return Promise.allSettled([
      api.daemonHealth(),
      refusal !== null ? Promise.reject(refusal) : kept !== null ? Promise.reject(kept) : api.daemonCacheAlternates(key),
      refusal !== null ? Promise.reject(refusal) : api.daemonCooldowns(),
      finalLookup === undefined ? api.getCacheEntry(shown, askedAgent) : null,
      // The module's counters, for what this server's counters say (shared with the findings' reads).
      api.getStats(),
    ] as const).then(async (results) => {
      let alternates: PromiseSettledResult<DaemonAlternatesResponse> = results[1];
      const lookupNow = finalLookup ?? (results[3] as PromiseSettledResult<CacheEntryResponse>);
      // The kept miss meets evidence that the URL moved: ask for the record now.
      if (
        kept !== null &&
        ((results[2].status === "fulfilled" && cooldownFor(normalizeCooldowns(results[2].value), key) !== null) ||
          lookupOf(lookupNow).kind === "current")
      ) {
        forgetMiss();
        [alternates] = await Promise.allSettled([api.daemonCacheAlternates(key)]);
      }
      if (alternates.status === "rejected" && isBusyAnswer(alternates.reason))
        throw alternates.reason;
      if (
        alternates.status === "rejected" &&
        alternates.reason instanceof Error &&
        (errorCode(alternates.reason) === "whole_server_console_only" || isHiddenFromPublic(alternates.reason) || isUnavailable(alternates.reason))
      ) {
        optimizerRefusal = alternates.reason;
      }
      const miss = alternates.status === "rejected" && alternates.reason instanceof Error && errorCode(alternates.reason) === "no_record_returned";
      if (miss && alternates.status === "rejected" && noRecord === null && !listed) {
        noRecord = alternates.reason as Error;
        noRecordAt = Date.now();
      }
      if (!miss) forgetMiss();
      missKept = miss && noRecord !== null && alternates.status === "rejected" && alternates.reason === noRecord && keptPolls > 0;
      const lookup = lookupNow;
      const busy = lookup.status === "rejected" && lookup.reason instanceof Error && isBusyAnswer(lookup.reason);
      if (!busy) lastLookup = lookup;
      if (lookupIsFinal(lookupOf(lookup).kind)) finalLookup = lookup;
      updatedAt = Date.now();
      const data = { health: results[0], alternates, cooldowns: results[2], lookup: lastLookup ?? lookup, stats: results[4] };
      if (
        key.site === undefined &&
        scope.isGlobal &&
        siteCheck !== "checking" &&
        alternates.status === "rejected" &&
        errorCode(alternates.reason) === "no_record_returned"
      ) {
        return checkSite(key).then(() => data);
      }
      return data;
    });
  }
  if (key === null) poll.stop(); // the misuse state never polls

  let healthData = $derived(
    poll.data?.health.status === "fulfilled" ? poll.data.health.value : null,
  );
  let healthError = $derived<Error | null>(
    poll.data?.health.status === "rejected" && poll.data.health.reason instanceof Error ? poll.data.health.reason : null,
  );
  let altResult = $derived(poll.data?.alternates);
  let altData = $derived(altResult?.status === "fulfilled" ? altResult.value : null);
  let altError = $derived<Error | null>(
    altResult?.status === "rejected" ? altResult.reason : null,
  );
  let belowFloor = $derived(
    healthData !== null && optimizerFloor(healthData.version) === "below",
  );
  let rows = $derived(sortVariantRows(toVariantRows(altData), sort));
  // The variants table holds variants only; the bookkeeping records sit under "Internal records".
  let variantRows = $derived(rows.filter((r) => !r.isSentinel));
  let internalRows = $derived(rows.filter((r) => r.isSentinel));
  let previews = $derived(rows.filter(previewable));

  // The variant whose before/after diff is open (one at a time).
  let compareId = $state<number | null>(null);
  let diffMode = $state<DiffMode>("slider");

  // The matching original's alternate id for a variant, or null (the
  // variant is itself an original or a sentinel, or no original bytes are
  // cached).
  function originalIdFor(row: VariantRow): number | null {
    if (row.isSentinel || row.format === "original" || row.id === null) return null;
    const original = findMatchingOriginal(row.raw, rows.map((r) => r.raw));
    const id = original?.alternate_id;
    if (typeof id === "number" && Number.isInteger(id) && id >= 0) return id;
    // No same-shaped original entry: compare against the cached original
    // bytes the optimizer keeps as its "original_content" record.
    return originalContentId(rows);
  }

  let compareRow = $derived(previews.find((r) => r.id === compareId) ?? null);
  let compareOriginalId = $derived(compareRow === null ? null : originalIdFor(compareRow));
  // Status over the normalized rows' raw entries (non-objects dropped).
  let status = $derived(computeUrlStatus(rows.map((r) => r.raw)));
  // "Partial" says what is still to come: the optimizer makes the copies over time.
  let partialNote = $derived(partialMissing(rows.map((r) => r.raw)));
  let cooldown = $derived(
    altData !== null && typeof altData.cooldown === "object" && altData.cooldown !== null
      ? altData.cooldown
      : null,
  );

  // The module's half, and what the page says around it.
  let lookup = $derived(lookupOf(poll.data?.lookup));
  // A URL the optimizer holds nothing for can still be in its cooldown list.
  let listedCooldown = $derived(
    key !== null && poll.data?.cooldowns.status === "fulfilled"
      ? cooldownFor(normalizeCooldowns(poll.data.cooldowns.value), key)
      : null,
  );
  let reasons = $derived(urlReasons(cooldown ?? listedCooldown, rows));
  let perVhost = $derived(errorCode(altError) === "whole_server_console_only");
  // A server without an optimizer: an ordinary state, on either console.
  let noOptimizer = $derived(
    errorCode(altError) === "daemon_not_configured" ||
      ["not-configured", "module-unsupported"].includes(optimizerAbsence(healthError) ?? ""),
  );
  // The optimizer log is the whole-server console's, and only where an optimizer is connected.
  let optimizerLogShown = $derived(
    altData !== null || (altError !== null && !perVhost && !noOptimizer && !isUnavailable(altError) && !isHiddenFromPublic(altError)),
  );
  let wholeServer = $derived(wholeServerLine(noOptimizer));
  // An optimizer below the floor cannot answer for the index: its "no record" says nothing.
  let tooOld = $derived(belowFloor && altError instanceof ApiError && (altError.status === 404 || altError.status === 501));
  let notInIndex = $derived(!tooOld && errorCode(altError) === "no_record_returned");
  let access = $derived<RecordAccess>(
    tooOld
      ? "unreadable"
      : altData !== null || notInIndex
        ? "read"
        : noOptimizer
          ? "none"
          : perVhost
            ? "not-here"
            : ["not-answering", "did-not-answer"].includes(optimizerAbsence(altError) ?? "")
              ? "not-answering"
              : "unreadable",
  );
  // A page gets help for a page that looks wrong in place of the resource reasons,
  // and its record is read as the HTML cache's.
  let isPage = $derived(isPageUrl(shown, rows));
  // The server reports an HTML cache (its counters): only then is an original alone explained as a page's.
  let htmlCache = $derived(
    poll.data?.stats.status === "fulfilled" && poll.data.stats.value.variables !== null && typeof poll.data.stats.value.variables === "object"
      ? reportsHtmlCache(poll.data.stats.value.variables as Record<string, unknown>, false)
      : false,
  );
  // The HTML cache's own store of the page, for the internal records' names.
  let storedPage = $derived(holdsStoredPage(rows));
  let verdict = $derived(
    urlVerdict({
      record: altData === null ? null : { rows, status },
      notInIndex,
      access,
      cooldown: cooldown ?? listedCooldown,
      lookup,
      listed,
      siteCheck: siteCheck === "unresolved" || siteCheck === "could-not-check" || siteCheck === "checking" ? siteCheck : null,
      page: isPage,
      htmlCache,
      nowMs: updatedAt ?? undefined,
    }),
  );
  // What this server's counters say, while the question is open; the usual
  // reasons only where the URL was seen and no counter says more (a note,
  // such as SVG and ICO files, asks for nothing and explains no other file).
  let stats = $derived(poll.data?.stats.status === "fulfilled" ? poll.data.stats.value : null);
  let counters = $derived(
    stats === null ? [] : counterReasons(stats.variables, typeof stats.timestamp_ms === "number" ? stats.timestamp_ms : Date.now()),
  );
  // Whose counts they are; unknown on a per-host console until the configuration says how the server counts.
  let countersCoverServer = $derived(
    !scope.isGlobal && scope.config?.perHostStatistics === undefined
      ? null
      : moduleCountsWholeServer(scope.isGlobal, scope.config?.perHostStatistics),
  );
  let pageLinks = $derived(pageCheckLinks(shown));
  let countersShown = $derived(!isPage && !["Optimized.", "Stored page.", "Being optimized now.", "Being rechecked.", "Still looking."].includes(verdict.word));
  let reasonsShown = $derived(!isPage && verdict.reasons && counters.every((c) => c.reason.note === true));
  // What the cache holds, from the record and the module's lookup only.
  let holds = $derived(
    cacheHolds({
      url: shown,
      rows: altData === null ? null : rows,
      notInIndex,
      access,
      recordError: altError,
      lookup,
      lookupError: poll.data?.lookup.status === "rejected" ? poll.data.lookup.reason : null,
      verdictText: verdict.text,
      htmlCache,
      nowMs: updatedAt ?? undefined,
    }),
  );
  // This URL's page on the whole-server console (null when the admin path is renamed).
  let globalHref = $derived(key === null ? null : openHref(globalConsoleHref(api.basePath, detailHref(key, { fromIndex: listed })), wholeServerReach.state));

  // This URL's page on its own host's console, where the module looks it up with that host's settings.
  let hostHref = $derived(key === null ? null : hostConsoleHref(api.basePath, key, window.location));

  // "Copy this answer": the verdict, the sizes and the reasons the page shows, as text.
  const consoleVersion = import.meta.env.VITE_APP_VERSION ?? "dev";
  function answerText(): string {
    const shownReasons =
      countersShown && counters.length > 0
        ? counters.map(({ reason, count }) => `${reason.label}: ${formatCount(count)}.`)
        : reasonsShown
          ? reasons.map((reason) => `${reason.title}.`)
          : [];
    return urlAnswerText(
      {
        url: shown,
        verdict: `${verdict.word}${verdict.text}`,
        holds: holds.map((row) => `${row.label}: ${row.state}${row.text ? ` ${row.text}` : ""}`),
        sizes: clientSentence(variantRows),
        reasons: shownReasons,
      },
      consoleVersion,
      Date.now(),
    );
  }

  const QUALITY_TITLE = "Visual quality score (SSIMULACRA2), 0 to 100. 70 and up is good.";

  function onsort(sortKey: VariantSortState["key"]) {
    sort = nextVariantSortState(sort, sortKey);
  }

  function onready(id: number, img: HTMLImageElement) {
    dims = { ...dims, [String(id)]: `${img.naturalWidth}×${img.naturalHeight}` };
  }

  // The preview helpers only run in the loaded branch, where `key` is set.
  function previewSrc(id: number): string {
    return key === null ? "" : api.daemonCacheContentUrl(key, id);
  }
  function previewProbe(id: number): Promise<number> {
    return key === null ? Promise.resolve(0) : api.daemonCacheContentStatus(key, id);
  }

  function altText(row: VariantRow): string {
    return row.format === "original"
      ? `Original variant ${row.id} of ${shown}`
      : `Optimized ${formatName(row.format || "unknown")} variant ${row.id} of ${shown}`;
  }
</script>

<div class="page">
  <PageHeader
    title={key === null ? "URL detail" : shown}
    addressTitle={key === null ? undefined : "url-detail-url"}
    updatedAt={updatedAt}
    refresh={
      // Without a URL there is nothing to refresh, so no controls at all.
      key === null
        ? undefined
        : {
            autoRefresh: poll.autoRefresh,
            intervalMs: POLL_MS,
            onToggle: () => (poll.autoRefresh ? poll.stop() : poll.start()),
            onRefresh: refresh,
            failedParts: () => [
              healthError,
              altError,
              poll.data?.lookup.status === "rejected" && !lookupRefused(lookup.kind) ? poll.data.lookup.reason : null,
            ],
          }
    }
  >
    {#snippet toolbar()}
      <a href={back.href} data-testid="url-back">Back to {back.label}</a>
    {/snippet}
  </PageHeader>

  {#if key === null}
    <div class="empty-state" data-testid="url-detail-misuse">
      <p class="empty-title">No URL to inspect</p>
      <p class="empty-detail">Enter a full URL below, or pick one from <a href="#/urls" title={URL_LIST_SUMMARY}>URLs</a>.</p>
    </div>
    <InspectUrlForm />
  {:else if poll.loading || (siteCheck === "checking" && !poll.data)}
    <p class="loading">Looking up this URL…</p>
  {:else if poll.data}
    <!-- The answer first, in words; the evidence follows. -->
    <p
      class="health-strip"
      class:health-strip-ok={verdict.level === "ok"}
      class:health-strip-info={verdict.level === "info"}
      data-testid="url-verdict"
    ><strong>{verdict.word}</strong>{verdict.text}{#if verdict.logLink}{" "}<a href={logsHrefFor(key, "optimizer")} data-testid="url-verdict-log">Optimizer log</a>{/if}{#if verdict.hostLink && hostHref !== null}{" "}<a href={hostHref} data-testid="url-verdict-host">Open it on {key.host}'s own console</a>{/if}</p>
    {#if missKept && noRecordAt !== null && notInIndex}
      <p class="note" data-testid="url-miss-kept">
        The optimizer was last asked for this record at {formatLocalDateTime(noRecordAt).slice(11)}; the page asks again
        within a minute, and Refresh asks now.
      </p>
    {/if}
    <p class="copy-answer"><CopyButton text={answerText} label="Copy this answer" testid="url-copy-answer" /></p>
    {#if altData}
      {@render optimizerRecord()}
    {:else if altError && !perVhost && !noOptimizer && (tooOld || errorCode(altError) !== "no_record_returned")}
      {@render optimizerNote(altError)}
    {/if}
    {#if optimizerLogShown}
      <p class="note optimizer-log" data-testid="url-optimizer-log">
        <a href={logsHrefFor(key, "optimizer")}>Search the optimizer log for this URL</a>
      </p>
    {/if}

    <div class="answer">
      <section class="card" data-testid="url-cache-holds" aria-labelledby="url-cache-holds-heading">
        <h2 class="card-title" id="url-cache-holds-heading">What the cache holds for this URL</h2>
        <dl class="holds">
          {#each holds as row (row.id)}
            <div class="holds-row" data-testid="url-holds-{row.id}">
              <dt>{row.label}</dt>
              <dd>
                {#if row.wholeServer && globalHref !== null}<a href={globalHref}>{row.state}</a>{:else}<strong
                  >{row.state}</strong
                >{/if}{row.text ? ` ${row.text}` : ""}
                <!-- On every rewritten URL, also after a failed or busy answer: the choice and the focus stay. -->
                {#if row.id === "rewrite-result" && row.state !== REWRITTEN_ONLY}
                  <form class="look-as control-group" data-testid="url-look-as" onsubmit={(e) => { e.preventDefault(); void lookUpAs(); }}>
                    <label class="field-label" for="url-look-as">Look up as</label>
                    <select id="url-look-as" class="field" bind:value={lookAs} onchange={() => { if (lookAs !== "custom") void lookUpAs(); }}>
                      <option value="desktop">{LOOKUP_AGENTS.desktop.label}</option>
                      <option value="phone">{LOOKUP_AGENTS.phone.label}</option>
                      <option value="custom">Custom User-Agent</option>
                    </select>
                    {#if lookAs === "custom"}
                      <input class="field" type="text" aria-label="Custom User-Agent" data-testid="url-look-as-custom" bind:value={customAgent} />
                      <button class="btn btn-secondary" type="submit">Look up</button>
                    {/if}
                  </form>
                {/if}
              </dd>
            </div>
          {/each}
        </dl>
        <p class="note" data-testid="url-module-log">
          <a href={logsHrefFor(key, "module")}>Search the module log for this URL</a>
        </p>
        {#if shown !== "" && purgeOn && !scope.publicByConfig}
          <p class="note" data-testid="url-purge-link">
            <a href={purgeHref(shown)}>Purge this URL</a>
          </p>
        {/if}
      </section>

      {#if isPage}
        <section class="card" data-testid="url-page-help" aria-labelledby="url-page-help-heading">
          <h2 class="card-title" id="url-page-help-heading">If this page looks wrong</h2>
          <ol class="reasons">
            <li>
              Load it without optimization:
              <a href={pageLinks.off} target="_blank" rel="noopener noreferrer" data-testid="url-page-off">{pageLinks.off}</a>
              <CopyButton text={pageLinks.off} testid="url-page-off-copy" />
              If it still looks wrong, the cause is elsewhere.
            </li>
            <li>
              If that fixes it, turn filters off one at a time:
              <code data-testid="url-page-filter">{pageLinks.oneFilterOff}</code>
              <CopyButton text={pageLinks.oneFilterOff} testid="url-page-filter-copy" />
              (if request options are allowed on this server).
              <a href="#/configuration">Configuration</a> lists the filters in force.
            </li>
            <li>
              Keep the fix: disable that filter, or exclude the URL with Disallow.
              <SnippetBlock id="url-page-fix" snippets={pageFixSnippets(shown)} />
            </li>
          </ol>
        </section>
      {/if}

      {#if countersShown}
        <section class="card" data-testid="url-counters" aria-labelledby="url-counters-heading">
          <h2 class="card-title" id="url-counters-heading">What the counters say</h2>
          {#if counters.length === 0}
            <p class="note" data-testid="url-counters-none">{COUNTERS_NONE}</p>
          {:else}
            <p class="note" data-testid="url-counters-note">{countersNote(countersCoverServer)}</p>
            <ul class="reasons" data-testid="url-counter-reasons">
              {#each counters as { reason, count, fix, logs } (reason.id)}
                <li data-testid="url-counter-{reason.id}">
                  <svelte:element this={reason.note === true ? "span" : "strong"}><a href={reasonHref(reason)}>{reason.label}</a>: {formatCount(count)}.</svelte:element>
                  {fix}{#if logs}{" "}<a href={logs} data-testid="url-counter-logs-{reason.id}">Which files</a>{/if}
                </li>
              {/each}
            </ul>
          {/if}
          <p class="check-title">Check it yourself</p>
          <p class="check-line">
            <code data-testid="url-check-command">{checkCommand(shown)}</code>
            <CopyButton text={checkCommand(shown)} testid="url-check-copy" />
          </p>
          <p class="note">{CHECK_READ}</p>
        </section>
      {/if}

      {#if reasonsShown}
        <section class="card" aria-labelledby="url-reasons-heading">
          <h2 class="card-title" id="url-reasons-heading">Usual reasons a URL is not optimized</h2>
          <ul class="reasons" data-testid="url-reasons">
            {#each reasons as reason (reason.id)}
              <li data-testid="url-reason-{reason.id}">
                <strong>{reason.title}.</strong>
                {#if reason.evidence !== null}
                  <strong data-testid="url-reason-evidence">{reason.evidence}</strong>
                {/if}
                {reason.text}
                <a href={reason.doc.href} target="_blank" rel="noopener noreferrer">{reason.doc.label}</a>
              </li>
            {/each}
          </ul>
        </section>
      {/if}
    </div>

    {#if perVhost || noOptimizer}
      <p class="note whole-server" data-testid="url-detail-per-vhost">
        {wholeServer.text}
        {#if wholeServer.link && globalHref !== null}
          Open this URL on the <a href={globalHref}>whole-server console</a>.
        {/if}
      </p>
    {/if}

    {#if altData}
      <details class="raw" data-testid="url-detail-raw">
        <summary>Raw record (JSON)</summary>
        <!-- svelte-ignore a11y_no_noninteractive_tabindex -->
        <pre class="raw-pre" role="region" aria-label="Raw record (JSON)" tabindex="0">{JSON.stringify(altData, null, 2)}</pre>
      </details>
    {/if}
  {/if}
</div>

<!-- Why the optimizer's record of the URL is not shown (the whole-server console's half). -->
{#snippet optimizerNote(altError: Error)}
    {#if isHiddenFromPublic(altError)}
      <div class="empty-state" data-testid="url-detail-hidden">
        <p class="empty-title">Hidden on a public console</p>
        <p class="empty-detail">{HIDDEN_ENTRY_NOTE}</p>
      </div>
    {:else if isUnavailable(altError)}
      <UnavailableCard testid="url-detail-unavailable" />
    {:else if belowFloor && altError instanceof ApiError && (altError.status === 404 || altError.status === 501)}
      <div class="empty-state" data-testid="url-detail-below-floor">
        <p class="empty-title">The optimizer is too old for this view</p>
        <p class="empty-detail">
          The optimizer is {typeof healthData?.version === "string" ? healthData.version : "an older version"},
          below the minimum {MIN_OPTIMIZER_VERSION} for the URL index.
        </p>
      </div>
    {:else if altError instanceof ApiError && altError.status === 404}
      <!-- A missing record is said by the verdict and the card's rows; this is the leaf itself missing. -->
      <div class="empty-state" data-testid="url-detail-no-support">
        <p class="empty-title">The URL index is not available here</p>
        <p class="empty-detail">
          This module version cannot show the optimizer's URL
          index; the rest of the console works as before.
        </p>
      </div>
    {:else if isDaemonUnavailable(altError)}
      <div class="empty-state" data-testid="url-detail-unreachable">
        <p class="empty-title">{optimizerUnavailableNote(altError).title}</p>
        <p class="empty-detail">{optimizerUnavailableNote(altError).detail}</p>
      </div>
    {:else}
      <LoadError error={altError} noun="this URL's variants" onretry={() => poll.refresh()} />
    {/if}
{/snippet}

<!-- A time cell: relative, with the exact time on hover. -->
{#snippet when(ms: number | null)}
  {#if ms !== null}
    <!-- Where the column is narrow the time breaks before "ago", never inside "89 d". -->
    <time datetime={formatIsoTitle(ms)} title={formatIsoTitle(ms)}><span class="span">{formatSpan((Date.now() - ms) / 1000)}</span> ago</time>
  {:else}
    —
  {/if}
{/snippet}

<!-- What the optimizer holds for the URL: its variants and their previews. -->
{#snippet optimizerRecord()}
    <!-- A record of bookkeeping entries only (a stored page, a file kept as it is) has no
         variants: no status or empty table beside the verdict, only the internal records. -->
    {#if variantRows.length > 0}
    <div class="info-grid card">
      <div class="info-item">
        <span class="metric-label">Status</span>
        <span class="info-value" data-testid="url-detail-status">{statusLabel(status)}{#if partialNote !== null}<span class="info-note" data-testid="url-detail-partial">: {partialNote}</span>{/if}</span>
      </div>
      <div class="info-item">
        <span class="metric-label">Variants</span>
        <span class="info-value" data-testid="url-detail-count">{variantRows.length}</span>
      </div>
    </div>

    <!-- The verdict already says a hold when the hold decided it. -->
    {#if cooldown && !["Being optimized now.", "On hold.", "Being rechecked."].includes(verdict.word)}
      <p class="notice notice-warning cooldown-banner" data-testid="url-detail-cooldown">{cooldownText(cooldown)}</p>
    {/if}

    {#if clientSentence(variantRows) !== null}
      <p class="note client-gets" data-testid="url-client-gets">{clientSentence(variantRows)}</p>
    {/if}
    <!-- A table that may scroll sideways is a named region that takes keyboard focus (WCAG 2.1.1). -->
    <!-- svelte-ignore a11y_no_noninteractive_tabindex -->
    <div class="table-frame variants-frame" role="region" aria-label="Variants" tabindex="0">
      <table data-testid="variants-table" class="data card-table">
        <thead>
          <tr>
            <SortableHeader label="Format" active={sort.key === "format"} ascending={sort.asc} onsort={() => onsort("format")} />
            <th scope="col">Viewport</th>
            <th scope="col">Density</th>
            <th scope="col">Data saver</th>
            <th scope="col">Compression</th>
            <th scope="col">Content type</th>
            <SortableHeader label="Size" active={sort.key === "size"} ascending={sort.asc} onsort={() => onsort("size")} align="right" />
            <SortableHeader label="Quality" title={QUALITY_TITLE} active={sort.key === "quality"} ascending={sort.asc} onsort={() => onsort("quality")} align="right" />
            <SortableHeader label="Responses" active={sort.key === "hits"} ascending={sort.asc} onsort={() => onsort("hits")} align="right" />
            <SortableHeader label="Last served" active={sort.key === "lastAccess"} ascending={sort.asc} onsort={() => onsort("lastAccess")} align="right" />
            <th scope="col" class="num">Stored</th>
          </tr>
        </thead>
        <tbody>
          {#each variantRows as row (row.rowKey)}
            <tr>
              <td data-label="Format">
                <FormatBadge format={row.format} />
                {#if row.contentClass}
                  <ContentClassBadge contentClass={row.contentClass} />
                {/if}
              </td>
              <td data-label="Viewport">{row.viewport || "—"}</td>
              <td data-label="Density">{row.density || "—"}</td>
              <td data-label="Data saver">{row.saveData ? "yes" : "no"}</td>
              <td data-label="Compression">{row.encoding === "" || row.encoding === "identity" ? "none" : row.encoding}</td>
              <!-- A long type ("application/javascript") may break after its slash. -->
              <td class="mono" data-label="Content type">{#each row.mimeType.split("/") as part, i (i)}{#if i > 0}/<wbr />{/if}{part}{/each}</td>
              <td class="num" data-label="Size">{row.size === null ? "—" : formatBytes(row.size)}</td>
              <td class="num" data-label="Quality">
                {#if row.quality !== null}
                  <QualityBadge score={row.quality} showLabel={false} />
                {:else}
                  —
                {/if}
              </td>
              <td class="num" data-label="Responses">{formatCount(row.hits)}</td>
              <td class="num when" data-label="Last served">{@render when(row.lastAccessMs)}</td>
              <td class="num when" data-label="Stored">{@render when(row.cachedAtMs)}</td>
            </tr>
          {/each}
        </tbody>
      </table>
    </div>
    {/if}
    <!-- The Quality header's explanation, readable without a pointer. -->
    {#if variantRows.some((row) => row.quality !== null)}
      <p class="note" data-testid="url-quality-note">Quality: {QUALITY_TITLE}</p>
    {/if}

    {#if internalRows.length > 0}
      <details class="internal" data-testid="url-internal-records">
        <summary>Internal records ({internalRows.length})</summary>
        <!-- svelte-ignore a11y_no_noninteractive_tabindex -->
        <div class="table-frame" role="region" aria-label="Internal records" tabindex="0">
          <table class="data card-table">
            <thead>
              <tr>
                <th scope="col" class="num">ID</th>
                <th scope="col">Record</th>
                <th scope="col" class="num">Size</th>
                <th scope="col" class="num">Stored</th>
              </tr>
            </thead>
            <tbody>
              {#each internalRows as row (row.rowKey)}
                <tr>
                  <td class="num" data-label="ID">{row.id ?? "—"}</td>
                  <td data-label="Record"><span class="sentinel">{sentinelLabel(row.sentinelName, storedPage)}</span></td>
                  <td class="num" data-label="Size">{row.size === null ? "—" : formatBytes(row.size)}</td>
                  <td class="num" data-label="Stored">{@render when(row.cachedAtMs)}</td>
                </tr>
              {/each}
            </tbody>
          </table>
        </div>
      </details>
    {/if}

    {#if previews.length > 0}
      <section class="previews-section" aria-labelledby="previews-heading">
        <h2 class="section-title" id="previews-heading">Variant previews</h2>
        <div class="preview-grid" data-testid="variant-previews">
          {#each previews as row (row.rowKey)}
            <figure class="card preview-card" data-testid="preview-{row.id}">
              <QueuedImage
                src={previewSrc(row.id ?? 0)}
                alt={altText(row)}
                limiter={previewLimiter}
                probe={() => previewProbe(row.id ?? 0)}
                onready={(img) => onready(row.id ?? 0, img)}
              />
              <figcaption>
                <FormatBadge format={row.format} />
                {#if row.size !== null}
                  <span class="preview-size">{formatBytes(row.size)}</span>
                {/if}
                {#if row.originalSize !== null && row.format !== "original" && row.size !== null && smallerText(row.originalSize, row.size) !== null}
                  <span class="preview-savings">{smallerText(row.originalSize, row.size)}</span>
                {/if}
                {#if row.quality !== null}
                  <span class="preview-quality">{visualQualityText(row.quality)}</span>
                {/if}
                {#if originalIdFor(row) !== null}
                  <button
                    type="button"
                    class="btn btn-secondary btn-compact compare-button"
                    data-testid="compare-{row.id}"
                    aria-pressed={compareId === row.id}
                    onclick={() => (compareId = compareId === row.id ? null : row.id)}
                  >{compareId === row.id ? "Hide comparison" : "Compare with original"}</button>
                {/if}
                {#if dims[String(row.id)]}
                  <span class="preview-dims">{dims[String(row.id)]}</span>
                {/if}
              </figcaption>
            </figure>
          {/each}
        </div>
        {#if compareRow !== null && compareRow.id !== null && compareOriginalId !== null}
          {#key compareRow.id}
            <div class="card compare-panel" data-testid="compare-panel">
              <h3 class="card-title">Variant {compareRow.id} against its original</h3>
              <div class="compare-modes control-group" role="group" aria-label="Comparison mode">
                <button
                  type="button"
                  class="btn btn-secondary"
                  aria-pressed={diffMode === "slider"}
                  onclick={() => (diffMode = "slider")}
                >Slider</button>
                <button
                  type="button"
                  class="btn btn-secondary"
                  aria-pressed={diffMode === "blink"}
                  onclick={() => (diffMode = "blink")}
                >Blink</button>
              </div>
              <ImageDiff
                beforeSrc={previewSrc(compareOriginalId)}
                afterSrc={previewSrc(compareRow.id)}
                beforeAlt={`Original variant ${compareOriginalId} of ${shown}`}
                afterAlt={altText(compareRow)}
                limiter={previewLimiter}
                beforeProbe={() => previewProbe(compareOriginalId ?? 0)}
                afterProbe={() => previewProbe(compareRow?.id ?? 0)}
                mode={diffMode}
              />
            </div>
          {/key}
        {/if}
      </section>
    {/if}

{/snippet}

<style>
  .previews-section {
    margin-top: var(--ps-space-lg);
  }

  .cooldown-banner {
    margin-top: var(--ps-space-md);
  }

  .variants-frame {
    /* Eleven columns: a tighter step between them keeps the table inside its
       frame on a desktop, with room to spare with wider glyphs too. */
    --ps-cell-pad-x: calc(var(--ps-space-sm) * 0.75);
    margin-top: var(--ps-space-md);
  }

  /* A header may wrap at its spaces ("Last served"), and a time before its
     "ago", to keep an eleven-column table in its frame with wider glyphs. */
  .variants-frame :global(thead th) {
    white-space: normal;
  }

  .variants-frame td.when {
    white-space: normal;
  }

  .span {
    white-space: nowrap;
  }

  .raw {
    margin-top: var(--ps-space-sm);
  }

  /* The module's answer and the reasons: side by side where there is room. */
  .answer {
    display: grid;
    grid-template-columns: repeat(auto-fit, minmax(min(100%, var(--ps-card-min)), 1fr));
    align-items: start;
    gap: var(--ps-space-md);
    margin-top: var(--ps-space-md);
  }

  .holds {
    margin: 0;
    font-size: var(--ps-font-size-sm);
    line-height: 1.5;
  }
  .holds-row + .holds-row {
    margin-top: var(--ps-space-sm);
  }
  .holds dt {
    font-weight: 600;
  }
  .holds dd {
    margin: 0;
  }
  .look-as {
    margin: var(--ps-space-xs) 0;
  }
  .copy-answer {
    margin: 0 0 var(--ps-space-md);
  }

  .client-gets {
    margin-top: var(--ps-space-md);
  }
  .internal {
    margin-top: var(--ps-space-sm);
  }

  .reasons {
    margin: 0;
    padding-left: var(--ps-space-lg);
    font-size: var(--ps-font-size-sm);
    line-height: 1.5;
  }

  .check-title {
    margin: var(--ps-space-md) 0 var(--ps-space-xs);
    font-weight: 600;
    font-size: var(--ps-font-size-sm);
  }
  .check-line {
    display: flex;
    flex-wrap: wrap;
    align-items: center;
    gap: var(--ps-space-sm);
    margin: 0;
  }
  .check-line code {
    word-break: break-all;
  }

  .reasons li + li {
    margin-top: var(--ps-space-sm);
  }

  .whole-server,
  .optimizer-log {
    margin-top: var(--ps-space-md);
  }

  .mono {
    font-family: var(--ps-font-mono);
    font-size: var(--ps-font-size-xs);
  }
  .sentinel {
    font-style: italic;
    color: var(--ps-text-secondary);
  }
  .preview-grid {
    display: grid;
    grid-template-columns: repeat(auto-fill, minmax(220px, 1fr));
    gap: var(--ps-space-md);
  }
  .preview-card {
    margin: 0;
    padding: var(--ps-space-sm);
  }
  .preview-card :global(img) {
    max-width: 100%;
    max-height: 240px;
    height: auto;
    display: block;
    margin: 0 auto;
    /* Transparent pixels need the checkerboard to be visible. */
    background: repeating-conic-gradient(var(--ps-border) 0% 25%, var(--ps-bg-secondary) 0% 50%) 50% / 16px 16px;
  }
  .preview-card figcaption {
    display: flex;
    flex-wrap: wrap;
    gap: var(--ps-space-sm);
    align-items: center;
    margin-top: var(--ps-space-sm);
    font-size: var(--ps-font-size-xs);
    color: var(--ps-text-secondary);
  }
  .compare-panel {
    margin-top: var(--ps-space-md);
  }
  .compare-modes {
    margin-bottom: var(--ps-space-sm);
  }
  .raw-pre {
    font-size: var(--ps-font-size-xs);
    font-family: var(--ps-font-mono);
    overflow-x: auto;
  }
</style>

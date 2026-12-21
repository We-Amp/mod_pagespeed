<!-- SPDX-License-Identifier: Apache-2.0 -->
<!-- Copyright (c) 2024-2026 We-Amp B.V. -->

<script lang="ts">
  import { onDestroy, type Snippet } from "svelte";
  import { setAutoRefresh } from "./api/auto-refresh";
  import { pollers, type RefreshOutcome } from "./api/poller";
  import CopyText from "./CopyText.svelte";
  import { TERMS } from "./data/terms";
  import { clock } from "./now.svelte";
  import { formatIsoTitle } from "./utils/format";
  import { REFRESH_RESULT_MS, pageOutcome, refreshResultText, updatedText } from "./utils/page-header";

  /** Without `onToggle` the page refreshes only when asked (Configuration). */
  interface RefreshControls {
    autoRefresh?: boolean;
    intervalMs?: number;
    onToggle?: () => void;
    /** Resolves to how the read ended. */
    onRefresh: () => Promise<RefreshOutcome>;
    /**
     * A page that reads several parts and shows each failure in place: its
     * error states, read after the refresh (pageOutcome), so the header
     * never says "Refreshed" above an error notice.
     */
    failedParts?: () => readonly unknown[];
  }

  interface Props {
    title: string;
    subtitle?: string;
    updatedAt?: number | null;
    refresh?: RefreshControls;
    toolbar?: Snippet;
    /**
     * Keep the header, and so its toolbar, in view while a long page scrolls.
     * Opt-in, and only on a desktop width: on a phone it would cover too much.
     */
    sticky?: boolean;
    /** The title is an address: set in mono and broken anywhere, with this test id. */
    addressTitle?: string;
  }

  let { title, subtitle, updatedAt = null, refresh, toolbar, sticky = false, addressTitle }: Props = $props();

  let busy = $state(false);
  // What the last refresh the viewer asked for came to; never a timer's.
  let result = $state("");
  let resultTimer: ReturnType<typeof setTimeout> | undefined;

  async function refreshNow(): Promise<void> {
    // A refresh in flight is answered once (Configuration reads without a poller).
    if (!refresh || busy) return;
    clearTimeout(resultTimer);
    result = "";
    busy = true;
    let outcome: RefreshOutcome;
    try {
      outcome = await refresh.onRefresh();
      if (refresh.failedParts) outcome = pageOutcome(outcome, refresh.failedParts());
    } catch {
      outcome = "failed";
    }
    busy = false;
    result = refreshResultText(outcome);
    resultTimer = setTimeout(() => (result = ""), REFRESH_RESULT_MS);
  }

  function toggle(): void {
    if (!refresh?.onToggle) return;
    const on = !refresh.autoRefresh;
    refresh.onToggle();
    setAutoRefresh(on);
  }

  // The refresh shortcut and "Try again" refresh every poller on screen:
  // through this member they get the same feedback as the button.
  const unregister = pollers.add({ refresh: refreshNow });
  onDestroy(() => {
    unregister();
    clearTimeout(resultTimer);
  });
</script>

<!-- Row 1: the title, with the refresh controls at the right. Row 2: the
     page's one-line intro. Row 3: the page's own controls, from the left. -->
<header class="page-header" class:sticky>
  <div class="page-title">
    <h1 class:address-title={addressTitle !== undefined} data-testid={addressTitle}>{title}</h1>
    {#if refresh}
      <div class="page-refresh control-group">
        {#if refresh.onToggle}
          <!-- The state is in the words and in aria-pressed; the name stays the same. -->
          <button
            type="button"
            class="btn refresh-toggle"
            aria-pressed={refresh.autoRefresh}
            title={refresh.autoRefresh ? "Pause auto-refresh on every page. Stays paused after a reload." : "Turn auto-refresh back on"}
            onclick={toggle}
          >
            <span class="refresh-dot" aria-hidden="true"></span>Auto-refresh<span aria-hidden="true"
              >{refresh.autoRefresh ? " on" : " off"}</span
            > · {Math.max(1, Math.round((refresh.intervalMs ?? 0) / 1000))} s
          </button>
        {/if}
        <button
          type="button"
          class="btn btn-icon"
          aria-label={TERMS.refresh}
          aria-busy={busy}
          title="Refresh now"
          onclick={refreshNow}
        >
          <svg
            viewBox="0 0 16 16"
            width="16"
            height="16"
            aria-hidden="true"
            fill="none"
            stroke="currentColor"
            stroke-width="1.5"
            stroke-linecap="round"
            stroke-linejoin="round"
          >
            <path d="M13.5 8a5.5 5.5 0 1 1-1.61-3.89" />
            <path d="M13.5 2.5v2.6h-2.6" />
          </svg>
        </button>
        <!-- The stamp counts once a second: keep it outside any live region. -->
        <span
          class="page-updated field-text"
          data-testid="page-updated"
          title={updatedAt === null ? undefined : formatIsoTitle(updatedAt)}
        >{updatedText(updatedAt, clock.now, refresh.autoRefresh ?? true, refresh.intervalMs)}</span>
        <span class="field-text page-updated" role="status" data-testid="refresh-result">{result}</span>
      </div>
    {/if}
  </div>
  {#if subtitle}<p class="page-subtitle"><CopyText text={subtitle} /></p>{/if}
  {#if toolbar}
    <div class="page-toolbar control-row">{@render toolbar()}</div>
  {/if}
</header>

<style>
  .page-header {
    display: flex;
    flex-direction: column;
    gap: var(--ps-space-sm);
    margin-bottom: var(--ps-space-md);
  }
  .page-title {
    display: flex;
    flex-wrap: wrap;
    align-items: center;
    justify-content: space-between;
    gap: var(--ps-space-sm) var(--ps-space-md);
  }
  .page-refresh {
    margin-left: auto;
  }
  /* On a phone the refresh controls wrap under the title: they start at the
     content edge, as the title does, not pushed to the right. */
  @media (max-width: 600px) {
    .page-title {
      justify-content: flex-start;
    }
    .page-refresh {
      margin-left: 0;
    }
  }
  .page-title h1 {
    margin: 0;
    font-size: var(--ps-type-title-size);
    font-weight: var(--ps-type-title-weight);
    letter-spacing: var(--ps-type-title-tracking);
  }
  .page-title h1.address-title {
    font-family: var(--ps-font-mono);
    font-size: var(--ps-font-size-lg);
    word-break: break-all;
  }
  .page-subtitle {
    margin: 0;
    font-size: var(--ps-font-size-sm);
    color: var(--ps-text-secondary);
  }
  .page-updated {
    font-size: var(--ps-font-size-xs);
  }
  /* Auto-refresh is a setting, not the page's action: no accent when on. */
  .refresh-dot {
    width: 0.5rem;
    height: 0.5rem;
    border: 1px solid currentColor;
    border-radius: 50%;
  }
  .refresh-toggle[aria-pressed="true"] .refresh-dot {
    border-color: var(--ps-success);
    background: var(--ps-success);
  }
  [aria-busy="true"] {
    cursor: progress;
    opacity: 0.6;
  }
  /* (768px: the console's phone breakpoint.) */
  @media (min-width: 769px) {
    /* A sticky header sits under the top bar, over the page's content. */
    .page-header.sticky {
      position: sticky;
      top: var(--ps-topbar-height);
      z-index: 5;
      background: var(--ps-bg);
      padding-bottom: var(--ps-space-sm);
    }
    /* Keyboard focus and in-page jumps stop below the sticky header. */
    :global(html:has(.page-header.sticky)) {
      scroll-padding-top: calc(var(--ps-topbar-height) + 8rem);
    }
  }
</style>

<!--
  SPDX-License-Identifier: Apache-2.0
  Copyright (c) 2024-2026 We-Amp B.V.
-->

<script lang="ts">
  // Inline "this refresh failed" notice. Shown above figures already on
  // screen when a poll fails, so a transient backend blip does not blank the
  // page (a first load with nothing to show is the page's LoadError). It says
  // how old the figures are and when the next attempt is (outside the live
  // region, which announces the fixed words once); the transport
  // message stays under "Technical details".
  import { clock } from "$lib/now.svelte";
  import { refreshNoticeText } from "$lib/utils/load-error";

  let {
    error,
    updatedAt = null,
    nextAt = null,
  }: {
    error: unknown;
    /** Epoch ms of the figures on screen, when the page knows it. */
    updatedAt?: number | null;
    /** Epoch ms of the next attempt (the poller's nextAt); null while paused. */
    nextAt?: number | null;
  } = $props();

  let text = $derived(error ? refreshNoticeText(error, updatedAt, nextAt, nextAt === null ? 0 : clock.now) : null);
</script>

{#if text}
  <!-- Only the fixed words are a live region: the countdown changes every
       second and would be announced again each time. -->
  <div class="notice notice-warning refresh-notice" data-testid="refresh-notice">
    <span class="refresh-notice-icon" aria-hidden="true">⚠</span>
    <div class="refresh-notice-body">
      <p>
        <span role="status" data-testid="refresh-notice-status">{text.line} {text.cause}</span>
        {#if text.retry !== null}
          <span data-testid="refresh-notice-retry">{text.retry}</span>
        {/if}
      </p>
      {#if text.raw !== null}
        <details class="refresh-notice-details">
          <summary>Technical details</summary>
          <p><code>{text.raw}</code></p>
        </details>
      {/if}
    </div>
  </div>
{/if}

<style>
  /* The frame and colours are the shared .notice; the icon sits beside the text. */
  .refresh-notice {
    display: flex;
    align-items: flex-start;
    gap: var(--ps-space-sm);
    margin-bottom: var(--ps-space-md);
  }

  .refresh-notice > * + * {
    margin-top: 0;
  }

  .refresh-notice-icon {
    flex-shrink: 0;
    color: var(--ps-warning-text);
  }

  .refresh-notice-details summary {
    cursor: pointer;
  }

  .refresh-notice-details code {
    font-family: var(--ps-font-mono);
  }
</style>

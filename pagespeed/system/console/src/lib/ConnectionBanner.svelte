<!--
  SPDX-License-Identifier: Apache-2.0
  Copyright (c) 2024-2026 We-Amp B.V.
-->

<script lang="ts">
  // Shown while the console cannot reach the server. Every page keeps its
  // last data and, with auto-refresh on, retries on its own, less often the
  // longer the outage lasts; paused, nothing retries until asked. "Try
  // again" asks every open panel again at once.
  import { onMount } from "svelte";
  import { TERMS } from "$lib/data/terms";
  import { formatClock } from "$lib/utils/format";
  import { connection, type ConnectionView } from "$lib/api/connection";
  import { pollers } from "$lib/api/poller";
  import { useConsole } from "$lib/api/context";
  import { router } from "$lib/router.svelte";
  import { autoRefreshOn, onAutoRefreshChange } from "$lib/api/auto-refresh";

  const { api } = useConsole();

  let view = $state<ConnectionView>(connection.view);
  let retrying = $state(false);

  onMount(() =>
    connection.subscribe((v) => {
      view = v;
    }),
  );
  // With auto-refresh paused nothing retries by itself: say so.
  let autoOn = $state(autoRefreshOn());
  onMount(() => onAutoRefreshChange((on) => (autoOn = on)));

  // Every open page's pollers may hit only optimizer endpoints (Optimizer
  // status): a plain 5xx there is neutral for the
  // connection state, so refreshing them alone can never prove the server
  // is back. Reading the configuration -- the same read the connection
  // monitor already treats as proof of reachability -- always accompanies
  // the refresh, regardless of which pages are open or what they poll.
  function probe(): Promise<void> {
    return api.getConfig().then(
      () => {},
      () => {},
    );
  }

  function retryNow(): void {
    retrying = true;
    Promise.all([pollers.refreshAll(), probe()]).finally(() => {
      retrying = false;
    });
  }
</script>

{#if view.status === "reconnecting"}
  <div class="connection-banner" role="alert" data-testid="connection-banner">
    <p class="connection-text" id="connection-banner-text">
      <strong>Cannot reach the web server.</strong>
      {autoOn ? "Retrying automatically." : "Auto-refresh is paused, so nothing retries."}{#if view.lastAnsweredAt !== null}{" "}Figures below are from {formatClock(view.lastAnsweredAt)}.{/if}
    </p>
    <!-- A page's own "Try again" may show at the same time: each is described by the sentence above it. -->
    <button type="button" class="btn btn-primary" aria-describedby="connection-banner-text" onclick={retryNow} disabled={retrying}>
      {retrying ? "Trying again…" : TERMS.tryAgain}
    </button>
    <!-- Not on the diagnostics page itself, where the link would lead nowhere. -->
    {#if router.path !== "#/support"}
      <a class="connection-diagnostics" href="#/support" data-testid="connection-diagnostics">Download diagnostics</a>
    {/if}
  </div>
{/if}

<style>
  .connection-banner {
    display: flex;
    flex-wrap: wrap;
    align-items: center;
    justify-content: space-between;
    gap: var(--ps-space-sm);
    margin-bottom: var(--ps-space-md);
    padding: var(--ps-space-sm) var(--ps-space-md);
    border: 1px solid var(--ps-border);
    border-left: 4px solid var(--ps-error);
    border-radius: var(--ps-border-radius);
    background: var(--ps-bg-secondary);
    color: var(--ps-text);
  }

  .connection-diagnostics {
    font-size: var(--ps-font-size-sm);
  }

  .connection-text {
    margin: 0;
    font-size: var(--ps-font-size-sm);
  }
</style>

<!--
  SPDX-License-Identifier: Apache-2.0
  Copyright (c) 2024-2026 We-Amp B.V.
-->

<script lang="ts">
  // The intro of a console its operator marked public (PublicAdminAccess):
  // fixed text that claims no access the option does not control, and links
  // only to pages that have something to show. The viewer can hide it.
  import { PRODUCT_NAME } from "$lib/data/product-facts-console";
  import { hideIntro, introHidden, type IntroFacts, introLinks } from "$lib/utils/public-intro";

  import { onMount } from "svelte";
  import { useConsole } from "$lib/api/context";

  let { facts, optimizerConfigured, basePath }: { facts: IntroFacts; optimizerConfigured: boolean; basePath: string } = $props();

  const { api } = useConsole();
  // Whether cache purging is on, as the Caches page reads it (the cache
  // leaf's purge_enabled): read once, while the card is shown. Unknown
  // (null, or a failed read) says nothing.
  let purgeEnabled = $state<boolean | null>(null);
  onMount(() => {
    if (introHidden(basePath)) return;
    api.getCacheStructure().then(
      (c) => {
        purgeEnabled = typeof c.purge_enabled === "boolean" ? c.purge_enabled : null;
      },
      () => {},
    );
  });

  /** The viewer hid it in this view; otherwise what they chose before, on this console. */
  let hiddenNow = $state(false);
  let hidden = $derived(hiddenNow || introHidden(basePath));
  let links = $derived(introLinks(facts, optimizerConfigured));

  function hide() {
    hiddenNow = true;
    hideIntro(basePath);
  }
</script>

{#if !hidden}
  <section class="card public-intro" data-testid="public-intro" aria-labelledby="public-intro-title">
    <div class="intro-head">
      <h2 class="card-title" id="public-intro-title">About this console</h2>
      <button type="button" class="btn btn-secondary btn-compact" data-testid="public-intro-hide" onclick={hide}>Hide</button>
    </div>
    <p>
      This is the {PRODUCT_NAME} admin console for this web server. Its operator has marked it as public
      (PublicAdminAccess). The figures are this server's own counters, and most reset when the server restarts.
      {#if purgeEnabled === false}Cache purging is off.{/if}
    </p>
    <p class="where" data-testid="public-intro-links">
      Where to look first:
      {#each links as link, i (link.href)}{i > 0 ? (i === links.length - 1 ? " and " : ", ") : ""}<a href={link.href}>{link.label}</a> ({link.what}){/each}.
    </p>
  </section>
{/if}

<style>
  .public-intro {
    margin-bottom: var(--ps-space-md);
  }
  .intro-head {
    display: flex;
    align-items: baseline;
    justify-content: space-between;
    gap: var(--ps-space-md);
  }
  .public-intro p {
    margin: var(--ps-space-xs) 0 0;
    max-width: 70ch;
  }
</style>

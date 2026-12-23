<!--
  SPDX-License-Identifier: Apache-2.0
  Copyright (c) 2024-2026 We-Amp B.V.
-->

<script lang="ts">
  // The intro of a console its operator marked public (PublicAdminAccess):
  // one line under the tiles, so the verdict comes first. Fixed text that
  // claims no access the option does not control, and links only to pages
  // that have something to show. The viewer can hide it.
  import { hideIntro, introHidden, type IntroFacts, introLinks } from "$lib/utils/public-intro";

  let {
    facts,
    optimizerConfigured,
    basePath,
    onhide = () => {},
  }: { facts: IntroFacts; optimizerConfigured: boolean; basePath: string; onhide?: () => void } = $props();

  /** The viewer hid it in this view; otherwise what they chose before, on this console. */
  let hiddenNow = $state(false);
  let hidden = $derived(hiddenNow || introHidden(basePath));
  let links = $derived(introLinks(facts, optimizerConfigured));

  function hide() {
    hiddenNow = true;
    hideIntro(basePath);
    onhide();
  }
</script>

{#if !hidden}
  <section class="public-intro" data-testid="public-intro" aria-label="About this console">
    <p data-testid="public-intro-links">
      Public console of a live web server. Figures are real. Most restart from zero when the web server restarts or reloads.
      Start with {#each links as link, i (link.href)}{i > 0 ? (i === links.length - 1 ? " or " : ", ") : ""}<a href={link.href}>{link.label}</a>{/each}.
      <a href="#/about" data-testid="public-intro-about">What this console shows</a>
    </p>
    <button type="button" class="btn btn-secondary btn-compact" data-testid="public-intro-hide" onclick={hide}>Hide</button>
  </section>
{/if}

<style>
  .public-intro {
    display: flex;
    align-items: baseline;
    justify-content: space-between;
    gap: var(--ps-space-md);
    margin-bottom: var(--ps-space-md);
    font-size: var(--ps-font-size-sm);
    color: var(--ps-text-secondary);
  }
  .public-intro p {
    margin: 0;
    max-width: 80ch;
  }
</style>

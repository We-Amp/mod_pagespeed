<!--
  SPDX-License-Identifier: Apache-2.0
  Copyright (c) 2024-2026 We-Amp B.V.
-->

<script lang="ts">
  // A setting to paste, one tab per web server syntax, with Copy. The tab is
  // preselected from the operator's choice or the server the module reports
  // (utils/dialect.ts); with neither, no tab is selected and the snippet asks
  // for a pick, showing the option's syntax-neutral form where it has one. A
  // choice moves every snippet on the page. Copy falls back to selecting the
  // text when the browser refuses the clipboard, which it does for a console
  // opened over plain HTTP.
  import { onDestroy, tick } from "svelte";
  import Tabs from "./Tabs.svelte";
  import {
    DIALECTS,
    SERVER_LABELS,
    chooseDialect,
    neutralSnippet,
    onDialectChoice,
    pickDialect,
    reportedServerType,
    type Dialect,
  } from "./utils/dialect";

  let { id, snippets }: { id: string; snippets: Partial<Record<Dialect, string>> } = $props();

  let tabs = $derived(DIALECTS.filter((d) => snippets[d.id] !== undefined));
  // Bumped on every choice, and when the server's report arrives: they live in a plain module, not in runes.
  let choices = $state(0);
  let active = $derived.by(() => {
    void choices;
    const id = pickDialect(tabs.map((d) => d.id));
    return tabs.find((d) => d.id === id);
  });
  let reported = $derived.by(() => {
    void choices;
    return reportedServerType();
  });
  let neutral = $derived(neutralSnippet(snippets));
  // A server the module reports that has no tab here (Envoy): said, so the pick is not a mystery.
  let reportedElsewhere = $derived(reported !== null && !tabs.some((d) => d.id === reported) ? SERVER_LABELS[reported] : null);
  let status = $state("");
  let code: HTMLElement | undefined = $state();

  onDestroy(
    onDialectChoice(() => {
      choices++;
      status = "";
    }),
  );

  async function copy() {
    // Emptied first, so a second Copy is announced again.
    status = "";
    await tick();
    try {
      await navigator.clipboard.writeText((active && snippets[active.id]) ?? "");
      status = "Copied";
    } catch {
      if (code === undefined) return;
      const selection = getSelection();
      selection?.selectAllChildren(code);
      let copied = false;
      try {
        copied = document.execCommand("copy");
      } catch {
        // Selected is enough.
      }
      if (copied) selection?.removeAllRanges();
      status = copied ? "Copied" : "Selected: copy it with the keyboard";
    }
  }
</script>

{#if tabs.length > 0}
  <!-- Off inside the findings' polite region: a tab change is not read out; "Copied" has its own status. -->
  <div class="snippet" aria-live="off" data-testid="snippet">
    <Tabs
      {tabs}
      active={active?.id ?? ""}
      label="Web server"
      idPrefix="snippet-{id}"
      panelId="snippet-{id}-panel"
      onselect={(d) => chooseDialect(d as Dialect)}
    />
    {#if active}
      <div id="snippet-{id}-panel" role="tabpanel" aria-labelledby="snippet-{id}-tab-{active.id}">
        <pre bind:this={code} data-testid="snippet-code">{snippets[active.id]}</pre>
        <p class="snippet-actions">
          <button
            type="button"
            class="btn btn-secondary btn-compact"
            data-testid="snippet-copy"
            onclick={copy}
          >Copy</button>
          <span role="status" data-testid="snippet-status">{status}</span>
          {#if reported === active.id}
            <span class="muted" data-testid="snippet-detected">Reported by the server: {SERVER_LABELS[reported]}</span>
          {/if}
        </p>
      </div>
    {:else}
      <div id="snippet-{id}-panel" data-testid="snippet-pick">
        {#if neutral !== null}
          <pre data-testid="snippet-neutral">{neutral}</pre>
        {/if}
        <p class="snippet-actions muted">
          {#if reportedElsewhere !== null}This server runs in {reportedElsewhere}; the tabs above are for the other web servers.{" "}{/if}{neutral !== null ? "Pick your web server for the line to paste." : "Pick your web server to see the setting."}
        </p>
      </div>
    {/if}
  </div>
{/if}

<style>
  .snippet {
    margin: 0 0 var(--ps-space-sm);
  }

  .snippet :global(.tabs) {
    margin-bottom: var(--ps-space-xs);
  }

  .snippet :global(.tab) {
    padding: var(--ps-space-xs) var(--ps-space-sm);
  }

  /* Long lines wrap, so the block never scrolls sideways; the copied text is the unwrapped one. */
  pre {
    margin: 0 0 var(--ps-space-xs);
    padding: var(--ps-space-sm);
    border: 1px solid var(--ps-border);
    border-radius: var(--ps-border-radius);
    background: var(--ps-bg);
    font-family: var(--ps-font-mono);
    font-size: var(--ps-font-size-xs);
    white-space: pre-wrap;
    overflow-wrap: anywhere;
  }

  .snippet-actions {
    display: flex;
    flex-wrap: wrap;
    align-items: center;
    gap: var(--ps-space-sm);
    margin: 0;
  }
</style>

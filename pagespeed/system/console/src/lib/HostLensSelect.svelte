<!--
  SPDX-License-Identifier: Apache-2.0
  Copyright (c) 2024-2026 We-Amp B.V.
-->

<script lang="ts">
  // The host lens control: all hosts, or one host the console has seen.
  // Host names are visitor-controlled: here they are option text and a
  // bound value only -- never markup, never a style.
  interface Props {
    id: string;
    testid: string;
    host: string | null;
    options: readonly string[];
    /**
     * False on a page without per-host figures: no control there. A host
     * that is selected is said in one line, as not applied on this page.
     */
    applied?: boolean;
    /** The host list has been read: only then does an empty list mean no hosts seen. */
    listRead?: boolean;
    onselect: (value: string) => void;
  }

  import { TERMS } from "$lib/data/terms";

  let { id, testid, host, options, applied = true, listRead = false, onselect }: Props = $props();
  // Nothing to choose from: say so, rather than offer a list of one.
  let empty = $derived(listRead && options.length === 0 && host === null);
</script>

{#if !applied}
  <!-- A page without per-host figures offers no control. A selected host is said, as not applied here. -->
  {#if host !== null}
    <span class="host-lens" data-testid={testid} data-list-read={listRead ? "true" : "false"}>
      <span class="lens-text" data-testid="{testid}-text"
        >{TERMS.hostFilter}: <span class="lens-value">{host} (not on this page)</span></span
      >
    </span>
  {/if}
{:else}
<span class="host-lens" data-testid={testid} data-list-read={listRead ? "true" : "false"}>
  <label for={id}>{TERMS.hostFilter}</label>
  <select
    {id}
    value={host ?? ""}
    disabled={empty}
    onchange={(e) => onselect(e.currentTarget.value)}
  >
    <option value="">{empty ? "No hosts seen yet" : "All hosts"}</option>
    {#each options as option (option)}
      <option value={option}>{option}</option>
    {/each}
  </select>
</span>
{/if}

<style>
  .host-lens {
    display: inline-flex;
    align-items: center;
    gap: var(--ps-space-sm);
    font-size: var(--ps-font-size-xs);
    font-weight: 600;
    min-width: 0;
  }

  label {
    white-space: nowrap;
  }

  /* One width on every page, whatever hosts it lists, so the top bar's
     right group never shifts when navigating; a long name is cut short.
     The compact control height: the band is a toolbar, not a form. */
  select {
    width: var(--ps-lens-width);
    max-width: 100%;
    min-width: 0;
    height: var(--ps-control-height-compact);
    padding: 0 var(--ps-space-sm);
    border: 1px solid var(--ps-border-control);
    border-radius: var(--ps-border-radius);
    background: var(--ps-bg);
    color: var(--ps-text);
    font-size: var(--ps-font-size-xs);
    text-overflow: ellipsis;
  }

  /* The words take the control's place and width, two short lines at
     most, so the band keeps its height and the top bar does not shift. */
  .lens-value {
    display: inline-block;
    width: var(--ps-lens-width);
    max-width: 100%;
    font-weight: 400;
    line-height: 1.2;
    vertical-align: middle;
    overflow-wrap: anywhere;
  }
</style>

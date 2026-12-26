<!--
  SPDX-License-Identifier: Apache-2.0
  Copyright (c) 2024-2026 We-Amp B.V.
-->

<script lang="ts">
  // The overview's findings, worst first: what is wrong, the fix, and where
  // to read more; a fix that names a setting comes with the setting to
  // paste. Log text a finding quotes is folded under "Show log lines", after
  // the written cause and the fix. Acknowledged findings wait in a collapsed group of their
  // own until their condition clears (alerts.ts). Messages and details may
  // carry message-log text -- visitor-controlled URLs and host names -- so
  // everything here renders as text; the only links are the rule's own
  // route and documentation constants.
  import { needsAction, NOTHING_TO_DO_IF_INTENDED, type ActiveAlert, type AlertSeverity, type EarlierFinding } from "$lib/alerts";
  import { formatClock } from "$lib/utils/format";
  import SnippetBlock from "./SnippetBlock.svelte";
  import CopyButton from "./CopyButton.svelte";
  import { findingCopyText } from "$lib/utils/share-text";

  let {
    findings,
    acknowledged,
    onAcknowledge,
    onUnacknowledge,
    earlier = [],
    coverNote = null,
  }: {
    findings: ActiveAlert[];
    acknowledged: ActiveAlert[];
    onAcknowledge: (id: string) => void;
    onUnacknowledge: (id: string) => void;
    /** Rate findings that are over: listed, never counted. */
    earlier?: EarlierFinding[];
    /** What the findings cover, when the statistics log seeded none of them. */
    coverNote?: string | null;
  } = $props();

  const consoleVersion = import.meta.env.VITE_APP_VERSION ?? "dev";
  const SEVERITY_WORD: Record<AlertSeverity, string> = { error: "Error", warning: "Warning", info: "Info" };
  // Findings need action (warning, error); notes (info) do not, and wait in a closed list.
  let actionable = $derived(findings.filter(needsAction));
  let notes = $derived(findings.filter((f) => !needsAction(f)));
  // What a screen reader hears when findings come or go: their labels, never
  // their messages, whose counts move on every refresh.
  let announced = $derived(
    actionable.length === 0
      ? ""
      : `${actionable.length} ${actionable.length === 1 ? "finding needs" : "findings need"} action: ${actionable.map((f) => f.label).join("; ")}.`,
  );
</script>

{#snippet fixLine(finding: ActiveAlert)}
  <!-- A finding's fix; a note's remark. "Nothing to do if that is intended." stands alone. -->
  {#if finding.fix === NOTHING_TO_DO_IF_INTENDED}
    <p class="finding-fix" data-testid="finding-fix">{finding.fix}</p>
  {:else}
    <p class="finding-fix" data-testid="finding-fix"><span class="fix-label">{needsAction(finding) ? "Fix:" : "Note:"}</span> {finding.fix}</p>
  {/if}
{/snippet}

{#snippet links(finding: ActiveAlert)}
  <!-- Copy: the finding as text, redacted as the diagnostics bundle is. -->
  <p class="finding-links">
    <CopyButton text={() => findingCopyText(finding, consoleVersion, Date.now())} label="Copy finding" testid="finding-copy-{finding.id}" />
    {#if finding.link || finding.doc}
      {#if finding.link}
        <a class="link-target" href={finding.link}>Details</a>
      {/if}
      {#if finding.doc}
        <a class="link-target" href={finding.doc} target="_blank" rel="noopener noreferrer">Documentation</a>
      {/if}
    {/if}
  </p>
{/snippet}

{#snippet acknowledgeButton(finding: ActiveAlert)}
  <button
    type="button"
    class="finding-button btn btn-secondary btn-compact"
    onclick={() => onAcknowledge(finding.id)}
    aria-label="Acknowledge {finding.label}"
  >Acknowledge</button>
{/snippet}

<!-- The live region holds the labels only, so a refresh that changes a figure is not read out again. -->
<p class="visually-hidden" role="status" aria-live="polite" data-testid="findings-announce">{announced}</p>
{#if actionable.length > 0}
  <section class="findings" aria-label="Findings" data-testid="alerts">
    <ul class="finding-list">
      {#each actionable as finding (finding.id)}
        <li class="finding finding-{finding.severity}" data-testid="alert-{finding.id}">
          <span class="level-badge level-badge-{finding.severity}">{SEVERITY_WORD[finding.severity]}</span>
          <div class="finding-body">
            <p class="finding-why">
              <strong class="finding-label">{finding.label}</strong>
              <span class="alert-message">{finding.message}</span>
            </p>
            {@render fixLine(finding)}
            {#if finding.snippets}
              <SnippetBlock id={finding.id} snippets={finding.snippets} />
            {/if}
            {#if finding.details.length > 0}
              <details class="finding-log" data-testid="finding-log">
                <summary>{finding.details.length === 1 ? "Show log line" : "Show log lines"}</summary>
                <ul class="finding-details" data-testid="finding-details">
                  {#each finding.details as line, i (i)}
                    <li>{line}</li>
                  {/each}
                </ul>
              </details>
            {/if}
            {@render links(finding)}
          </div>
          {@render acknowledgeButton(finding)}
        </li>
      {/each}
    </ul>
  </section>
{/if}

{#if notes.length > 0}
  <!-- Notes need no action: closed by default, one compact row each. -->
  <details class="notes" data-testid="notes-list">
    <summary>Notes ({notes.length})</summary>
    <ul class="finding-list">
      {#each notes as finding (finding.id)}
        <li class="finding finding-note" data-testid="alert-{finding.id}">
          <span class="level-badge level-badge-info">Note</span>
          <div class="finding-body">
            <p class="finding-why">
              <strong class="finding-label">{finding.label}</strong>
              <span class="alert-message">{finding.message}</span>
            </p>
            {@render fixLine(finding)}
            {#if finding.details.length > 0}
              <details class="finding-log" data-testid="finding-log">
                <summary>{finding.details.length === 1 ? "Show log line" : "Show log lines"}</summary>
                <ul class="finding-details" data-testid="finding-details">
                  {#each finding.details as line, i (i)}
                    <li>{line}</li>
                  {/each}
                </ul>
              </details>
            {/if}
            {@render links(finding)}
          </div>
          {@render acknowledgeButton(finding)}
        </li>
      {/each}
    </ul>
  </details>
{/if}

{#if acknowledged.length > 0}
  <details class="acknowledged" data-testid="findings-acknowledged">
    <summary>Acknowledged ({acknowledged.length})</summary>
    <ul class="finding-list">
      {#each acknowledged as finding (finding.id)}
        <li class="finding finding-note" data-testid="acknowledged-{finding.id}">
          <span class="level-badge level-badge-info">Info</span>
          <div class="finding-body">
            <p class="finding-why">
              <strong class="finding-label">{finding.label}</strong>
              <span class="alert-message">{finding.message}</span>
            </p>
          </div>
          <button
            type="button"
            class="finding-button btn btn-secondary btn-compact"
            onclick={() => onUnacknowledge(finding.id)}
            aria-label="Restore {finding.label}"
          >Restore</button>
        </li>
      {/each}
    </ul>
  </details>
{/if}

{#if earlier.length > 0}
  <ul class="findings-earlier" data-testid="findings-earlier">
    {#each earlier as item (item.id)}
      <li data-testid="earlier-{item.id}">
        Earlier: {item.label}{item.fromLog ? " rose in the last hour" : ""}, last seen {formatClock(item.lastSeen)}
      </li>
    {/each}
  </ul>
{/if}
{#if coverNote}
  <p class="findings-cover" data-testid="findings-cover">{coverNote}</p>
{/if}
{#if findings.length > 0 || acknowledged.length > 0}
  <p class="findings-foot"><a href="#/support" data-testid="findings-diagnostics">Download diagnostics</a></p>
{/if}

<style>
  .findings-foot {
    margin: var(--ps-space-sm) 0 var(--ps-space-md);
    font-size: 0.875rem;
  }

  .findings-earlier,
  .findings-cover {
    margin: var(--ps-space-sm) 0 var(--ps-space-md);
    color: var(--ps-text-secondary);
    font-size: 0.875rem;
  }

  .findings-earlier {
    padding: 0;
    list-style: none;
  }

  .findings {
    margin-bottom: var(--ps-space-md);
  }

  .finding-list {
    display: flex;
    flex-direction: column;
    gap: var(--ps-space-sm);
    margin: 0;
    padding: 0;
    list-style: none;
  }

  /* Text stays in --ps-text (AA contrast); the severity colour is on the border and the badge. */
  .finding {
    display: flex;
    flex-wrap: wrap;
    align-items: flex-start;
    gap: var(--ps-space-sm) var(--ps-space-md);
    padding: var(--ps-space-sm) var(--ps-space-md);
    border: 1px solid var(--ps-border);
    border-left-width: var(--ps-severity-rule-width);
    border-radius: var(--ps-border-radius);
    background: var(--ps-bg-secondary);
    color: var(--ps-text);
  }

  .finding-error {
    border-left-color: var(--ps-severity-error);
  }

  .finding-warning {
    border-left-color: var(--ps-severity-warning);
  }

  /* A note needs no action: a neutral rule, not the accent colour. */
  .finding-note {
    border-left-color: var(--ps-severity-info);
  }

  /* The text keeps a readable measure and the button follows it; the bar
     itself still spans the row. */
  .finding-body {
    flex: 0 1 75ch;
    min-width: 0;
    font-size: var(--ps-font-size-sm);
    overflow-wrap: anywhere;
  }

  .finding-why,
  .finding-fix,
  .finding-links {
    margin: 0 0 var(--ps-space-xs);
  }

  .finding-label {
    margin-right: var(--ps-space-xs);
  }

  /* Log text as the server wrote it waits behind the written sentence and the fix. */
  .finding-log {
    margin: 0 0 var(--ps-space-xs);
  }

  .finding-log summary {
    width: fit-content;
    min-height: 24px;
    cursor: pointer;
    color: var(--ps-text-secondary);
  }

  /* Its width comes from the text block, never from a line's length: a long line wraps. */
  .finding-details {
    contain: inline-size;
    margin: var(--ps-space-xs) 0 0 var(--ps-space-md);
    padding: 0;
    list-style: none;
    font-family: var(--ps-font-mono);
    font-size: var(--ps-font-size-xs);
  }

  .finding-details li + li {
    margin-top: var(--ps-space-xs);
  }

  .fix-label {
    font-weight: 600;
  }

  .finding-links {
    display: flex;
    flex-wrap: wrap;
    gap: var(--ps-space-md);
  }

  .finding-links a {
    color: var(--ps-primary);
  }

  /* Acknowledge sits at the card's top right. */
  .finding-button {
    flex-shrink: 0;
    margin-left: auto;
  }

  .finding-button:focus-visible {
    background: var(--ps-surface-hover);
  }

  .notes,
  .acknowledged {
    margin-bottom: var(--ps-space-md);
    font-size: var(--ps-font-size-sm);
  }

  .notes summary,
  .acknowledged summary {
    cursor: pointer;
    color: var(--ps-text-secondary);
    margin-bottom: var(--ps-space-sm);
  }
</style>

<!--
  SPDX-License-Identifier: Apache-2.0
  Copyright (c) 2024-2026 We-Amp B.V.
-->

<script lang="ts">
  // One part of a page could not be read or done: the title in words ("Could
  // not read the module log."), the likely cause as a sentence, and the
  // transport message folded under "Technical details", never on the page.
  import { describeLoadError } from "$lib/utils/load-error";

  let {
    title,
    error,
    detail = null,
    testid,
    tone = "plain",
  }: {
    title: string;
    error: unknown;
    /** A sentence the server gave as its reason, shown after the cause. */
    detail?: string | null;
    testid?: string;
    /** "plain": a source note among others; "error": a failed action. */
    tone?: "plain" | "error";
  } = $props();

  let text = $derived(describeLoadError(error, ""));
</script>

<div class="notice read-failure" class:notice-error={tone === "error"} data-testid={testid} role={tone === "error" ? "alert" : undefined}>
  <p>{title} {text.cause}{#if detail}{" "}{detail}{/if}</p>
  {#if text.raw !== null}
    <details class="read-failure-details">
      <summary>Technical details</summary>
      <p><code>{text.raw}</code></p>
    </details>
  {/if}
</div>

<style>
  .read-failure-details summary {
    cursor: pointer;
  }

  .read-failure-details code {
    font-family: var(--ps-font-mono);
  }
</style>

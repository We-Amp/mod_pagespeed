<!-- SPDX-License-Identifier: Apache-2.0 -->
<!-- Copyright (c) 2024-2026 We-Amp B.V. -->
<script lang="ts">
  // A Copy button for a piece of text, with a status line that announces the result.
  import { tick } from "svelte";
  import { copyStatus, copyToClipboard } from "./utils/clipboard";

  let {
    text,
    label = "Copy",
    testid = "copy",
  }: { text: string | (() => string); label?: string; testid?: string } = $props();

  let status = $state("");

  async function copy() {
    // Emptied first, so a second Copy is announced again.
    status = "";
    await tick();
    status = copyStatus(await copyToClipboard(typeof text === "function" ? text() : text));
  }
</script>

<span class="copy-button"
  ><button type="button" class="btn btn-secondary btn-compact" data-testid={testid} onclick={copy}>{label}</button>
  <span role="status" class="copy-status" data-testid="{testid}-status">{status}</span></span
>

<style>
  .copy-status:not(:empty) {
    margin-left: var(--ps-space-xs);
  }

  .copy-status {
    font-size: var(--ps-font-size-xs);
    color: var(--ps-text-secondary);
  }
</style>

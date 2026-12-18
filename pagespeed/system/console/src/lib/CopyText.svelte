<!-- SPDX-License-Identifier: Apache-2.0 -->
<!-- Copyright (c) 2024-2026 We-Amp B.V. -->
<script lang="ts">
  // A line of copy that may name an option between backticks: the option is
  // set in mono, the rest as text.
  import { codeSegments } from "$lib/utils/format";

  let { text }: { text: string } = $props();
</script>

{#each codeSegments(text) as part, i (i)}{#if part.code}<code>{part.text}</code>{:else}{part.text}{/if}{/each}

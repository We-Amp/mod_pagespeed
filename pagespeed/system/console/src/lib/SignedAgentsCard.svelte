<!-- SPDX-License-Identifier: Apache-2.0 -->
<!-- Copyright (c) 2026 We-Amp B.V. -->

<script lang="ts">
  // Signed agents by signer (utils/web-bot-auth-signers.ts). Every name,
  // directory, key and claimed host is shown as text: they come from the
  // server's configuration, from fetched key directories, or from the
  // requester, never as markup.
  import { SIGNERS_TEXT as t, signerLead, signerPrecisionLabel, signersSeen, type SignerBreakdownView } from "$lib/utils/web-bot-auth-signers";

  let { view, wholeServerConsole }: { view: SignerBreakdownView; wholeServerConsole: boolean } = $props();
  const seen = $derived(signersSeen(view));
  // The directory column only where some row names a directory other than its label.
  const directories = $derived(view.counting && view.rows.some((r) => r.directory !== null));
</script>

<section class="daemon-section" id="signed-agents" aria-labelledby="signed-agents-heading" data-testid="signed-agents">
  <h2 class="section-title" id="signed-agents-heading">
    {t.heading}
    {#if view.counting}<span class="badge badge-outline precision" data-testid="signed-agents-precision">{signerPrecisionLabel(view.exact, wholeServerConsole)}</span>{/if}
  </h2>
  {#if !view.counting}
    <p class="note" data-testid="signed-agents-off">{t.notCounting}</p>
  {:else if !seen}
    <p class="note" data-testid="signed-agents-empty">{t.empty}</p>
  {:else}
    <p class="note" data-testid="signed-agents-lead">{signerLead(view, wholeServerConsole)}</p>
    <table class="data-inline wrap-table" data-testid="signed-agents-table">
      <thead>
        <tr><th scope="col">{t.signer}</th>{#if directories}<th scope="col">{t.directory}</th>{/if}<th scope="col" class="num">{t.requests}</th></tr>
      </thead>
      <tbody>
        {#each view.rows as row, i (i)}
          <tr data-testid="signed-agents-row">
            <th scope="row" class="name">{row.label}{#if row.key}<br /><code class="key">{row.key}</code>{/if}</th>
            {#if directories}<td class="name">{row.directory ?? ""}</td>{/if}
            <td class="num">{row.count.text}</td>
          </tr>
        {/each}
        {#if view.other}
          <tr data-testid="signed-agents-other"><th scope="row">{t.other}</th>{#if directories}<td></td>{/if}<td class="num">{view.other.text}</td></tr>
        {/if}
      </tbody>
      <tfoot>
        <tr data-testid="signed-agents-total"><th scope="row">{t.total}</th>{#if directories}<td></td>{/if}<td class="num">{view.verified.text}</td></tr>
      </tfoot>
    </table>
    {#if !view.unknown.zero}
      <p class="note" data-testid="signed-agents-unknown">{t.unknown}: {view.unknown.text}</p>
    {/if}
    {#if view.exact && (view.claimedHosts.length > 0 || view.otherHosts || view.noClaimedHost)}
      <h3 class="sub-title" id="signed-agents-claimed-heading">{t.claimedHeading}</h3>
      <table class="data-inline wrap-table" data-testid="signed-agents-claimed" aria-labelledby="signed-agents-claimed-heading">
        <thead><tr><th scope="col">{t.claimedHost}</th><th scope="col" class="num">{t.requests}</th></tr></thead>
        <tbody>
          {#each view.claimedHosts as row, i (i)}
            <tr data-testid="signed-agents-claimed-row"><th scope="row" class="name">{row.host}</th><td class="num">{row.count.text}</td></tr>
          {/each}
          {#if view.otherHosts}<tr><th scope="row">{t.otherHosts}</th><td class="num">{view.otherHosts.text}</td></tr>{/if}
          {#if view.noClaimedHost}<tr><th scope="row">{t.noClaimedHost}</th><td class="num">{view.noClaimedHost.text}</td></tr>{/if}
        </tbody>
      </table>
    {/if}
    {#if !view.exact}<p class="note" data-testid="signed-agents-approximate">{t.approximateNote}</p>{/if}
  {/if}
</section>

<style>
  .precision {
    margin-left: var(--ps-space-xs);
    vertical-align: middle;
    font-weight: 500;
  }
  .name {
    overflow-wrap: anywhere;
  }
  .key {
    font-size: var(--ps-font-size-xs, 0.75rem);
  }
  .sub-title {
    margin: var(--ps-space-md) 0 var(--ps-space-xs);
    font-size: var(--ps-font-size-base, 1rem);
    font-weight: 600;
  }
</style>

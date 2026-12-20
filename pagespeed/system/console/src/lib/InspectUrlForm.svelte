<!--
  SPDX-License-Identifier: Apache-2.0
  Copyright (c) 2024-2026 We-Amp B.V.
-->

<script lang="ts">
  // "Inspect a URL": paste a full URL, press Enter, land on that URL's page
  // (the same on every console). The text is parsed in the browser and
  // becomes a route. On the whole-server console one row of the URL index
  // for the host is read first (once per host per session), so the route
  // carries the optimizer's site key: a cache partitioned by site answers
  // only for a sited key. Any failure navigates with the key as pasted.
  // Text that is not a full URL stays in the box with one line saying what
  // is expected.
  import { useConsole } from "$lib/api/context";
  import { router } from "$lib/router.svelte";
  import { inspectTarget } from "$lib/utils/url-inspect";
  import { resolveSite, withSite } from "$lib/utils/site-resolve";
  import { detailHref } from "$lib/utils/urls-api";

  const { api, scope } = useConsole();

  let text = $state("");
  let problem = $state("");
  let resolving = $state(false);

  async function submit(event: SubmitEvent) {
    event.preventDefault();
    if (text.trim() === "" || resolving) return;
    const target = inspectTarget(text);
    if (!target.ok) {
      problem = target.message;
      return;
    }
    problem = "";
    if (!scope.isGlobal) {
      router.navigate(target.href);
      return;
    }
    resolving = true;
    try {
      const resolution = await resolveSite(target.key, (host) => api.daemonCacheUrls(0, 1, host));
      // No index marker: the site came from the host, not from this URL's own row.
      router.navigate(detailHref(withSite(target.key, resolution)));
    } finally {
      resolving = false;
    }
  }
</script>

<div class="inspect" data-testid="inspect-url-form">
  <form class="control-group" onsubmit={submit} novalidate>
    <label class="field-label" for="inspect-url">Inspect a URL</label>
    <input
      id="inspect-url"
      class="field inspect-field"
      type="search"
      inputmode="url"
      autocomplete="off"
      autocapitalize="off"
      spellcheck="false"
      placeholder="https://www.example.com/page-or-file"
      data-testid="inspect-url"
      aria-describedby="inspect-url-help inspect-url-problem"
      aria-invalid={problem !== "" ? "true" : undefined}
      bind:value={text}
      oninput={() => (problem = "")}
    />
    <button class="btn btn-secondary" type="submit" aria-disabled={resolving}>Inspect</button>
  </form>
  <p class="note inspect-help" id="inspect-url-help">A page, image, stylesheet or script URL</p>
  <!-- Always in the page, so a screen reader hears the line when it appears. -->
  <p class="note inspect-problem" id="inspect-url-problem" role="status" data-testid="inspect-url-problem">{problem}</p>
</div>

<style>
  .inspect {
    margin: 0 0 var(--ps-space-md);
  }

  /* Wide enough for a URL, never wider than the page. */
  .inspect-field {
    flex: 1 1 var(--ps-search-width);
    max-width: var(--ps-card-max);
  }

  .inspect-help,
  .inspect-problem {
    margin: var(--ps-space-xs) 0 0;
  }

  .inspect-problem:empty {
    margin: 0;
  }
</style>

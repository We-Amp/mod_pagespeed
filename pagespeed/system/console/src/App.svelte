<!--
  SPDX-License-Identifier: Apache-2.0
  Copyright (c) 2024-2026 We-Amp B.V.
-->

<script lang="ts">
  import { checkWholeServerReach, wholeServerReach } from "$lib/whole-server-reach.svelte";
  import { onMount, tick, untrack, type Component } from "svelte";
  import { AdminApiClient } from "$lib/api/client";
  import { connection, optimizerPresence, partlyConnectedText, type ConnectionView } from "$lib/api/connection";
  import { unavailable } from "$lib/api/unavailable";
  import { provideConsole } from "$lib/api/context";
  import { pollers } from "$lib/api/poller";
  import { autoRefreshOn, onAutoRefreshChange } from "$lib/api/auto-refresh";
  import ConnectionBanner from "$lib/ConnectionBanner.svelte";
  import { HostLens, activeLensHost } from "$lib/host-lens.svelte";
  import { TERMS } from "$lib/data/terms";
  import HostLensSelect from "$lib/HostLensSelect.svelte";
  import { ConsoleScope } from "$lib/console-scope.svelte";
  import { Findings } from "$lib/findings.svelte";
  import { FINDINGS_INTERVAL_MS, sharedReads } from "$lib/utils/findings";
  import { hostSavingsView } from "$lib/utils/host-savings";
  import { findingsCountText } from "$lib/utils/findings";
  import LoadError from "$lib/LoadError.svelte";
  import { NAV_GROUPS, router, routes } from "$lib/router.svelte";
  import { SERVER_PAGE_LINKS, type Route } from "$lib/routes";
  import { configAnswered } from "$lib/utils/config-scope";
  import { SHOWCASE_PATH, landedBare } from "$lib/utils/showcase";
  import ShortcutHelp from "$lib/ShortcutHelp.svelte";
  import { ShortcutReader, goKeysFor, setShortcutsOn, shortcutsOn, takesTyping } from "$lib/shortcuts";
  import { isNavActive, navKeyHint, serverPageHref } from "$lib/utils/nav";
  import { detectBasePath } from "$lib/utils/base-path";
  import { noteServerType } from "$lib/utils/dialect";
  import { DEFAULT_PATH, LatestGate, pageTitle } from "$lib/utils/hash-route";
  import { LensFollower, lensAddressRewrite, lensFromParams, lensStorageKey, loadLens, withLens } from "$lib/utils/host-lens";
  import { markProgrammaticFocus } from "$lib/utils/programmatic-focus";
  import { moduleTag } from "$lib/utils/versions";
  import { SCOPE_CHIP_LINK_SUFFIX, SCOPE_CHIP_LINK_TITLE, scopeChipHref, scopeExplanation } from "$lib/utils/scope-chip";
  import { globalConsoleHref } from "$lib/utils/urls-api";
  import { CONSOLE_TITLE, PRODUCT_DISPLAY_NAME, PRODUCT_NAME, WEBSITE, WEBSITE_HOST } from "$lib/data/product-facts-console";

  const { basePath, isGlobal: pathSaysGlobal } = detectBasePath();
  /** After the first page's own reads, so an answer it already has is reused. */
  const HOST_LIST_DELAY_MS = 1500;
  /** A failed host-list read is tried again this many times, first after this wait, then three times longer. */
  const HOST_LIST_RETRIES = 2;
  const HOST_LIST_RETRY_MS = 4000;
  const api = new AdminApiClient(basePath);
  // A per-host console asks once whether its whole-server console opens from
  // here; the links to it are hidden where it refuses visitors.
  checkWholeServerReach(api.basePath);
  const scope = new ConsoleScope(pathSaysGlobal, window.location.host);
  // The host lens: a shared link's lens= wins over the remembered one. Each
  // console remembers its own (lensStorageKey), and only the whole-server
  // console ever selects or stores one: a per-host console's link with
  // lens= changes nothing.
  const lensKey = lensStorageKey(api.basePath);
  const lens = new HostLens(scope.isGlobal ? loadLens(undefined, lensKey) : null, lensKey);
  const linkedLens = lensFromParams(router.params);
  if (scope.isGlobal && linkedLens !== null) lens.select(linkedLens);
  // The findings live here, not on the Overview: every page shows their
  // count, and their history survives navigation (findings.svelte.ts).
  const findings = new Findings();
  findings.bind(scope);
  findings.startSampler(api, import.meta.env.VITE_APP_VERSION ?? "dev", () => router.currentRoute.path === DEFAULT_PATH);
  void scope.configRead.then(() => findings.seed(api, { isGlobal: scope.isGlobal, publicByConfig: scope.publicByConfig }));
  // The host filter's list, read once for the session from the optimizer's
  // per-host serves (an answer a page or the findings read within the
  // findings interval is reused), so every page offers the same hosts.
  // Only the server's own hosts: hosts named in log lines are left out.
  // Whether this is the whole-server console is known once the
  // configuration has answered (a renamed admin path says nothing), so the
  // scope is tested then, as the findings seed above does.
  // A failed read (an optimizer restarting or busy as the console opens) is
  // tried again, twice, after a longer wait each time. A retry reuses only
  // a successful answer from the last second, never a failure.
  const readHostList = (retriesLeft: number, nextDelayMs: number, retry = false) =>
    sharedReads(api, retry ? 1000 : FINDINGS_INTERVAL_MS, !retry)
      .daemonStats()
      .then(
        (stats) => {
          lens.observe(hostSavingsView(stats?.serve_savings_by_host)?.hosts.map((r) => r.host) ?? []);
          lens.markListRead();
        },
        () => {
          if (retriesLeft > 0) setTimeout(() => void readHostList(retriesLeft - 1, nextDelayMs * 3, true), nextDelayMs);
        },
      );
  void scope.configRead.then(() => {
    if (!scope.isGlobal) return;
    setTimeout(() => void readHostList(HOST_LIST_RETRIES, HOST_LIST_RETRY_MS), HOST_LIST_DELAY_MS);
  });
  provideConsole({ api, scope, lens, findings });
  let lensHost = $derived(activeLensHost(scope, lens));

  // A link followed later can carry lens= too, and a renamed whole-server
  // admin path is known as such only once the configuration answers: then
  // the remembered lens is restored (LensFollower). A navigation and the
  // scope are the only dependencies; the address is read live, untracked,
  // as the control rewrites it in place. Whenever a lens is active, the
  // address carries it: an address typed or followed without lens= is
  // rewritten in place (replaceState -- no history entry, no reload, no
  // hashchange, so this cannot loop). Every navigation counts, also one to
  // the address as it was before such a rewrite (router.navigations; the
  // router's hash is not written, which would reload the page). A per-host
  // console never does.
  const lensFollower = new LensFollower(scope.isGlobal, () => loadLens(undefined, lensKey));
  $effect(() => {
    void router.navigations;
    const isGlobal = scope.isGlobal;
    untrack(() => {
      const next = lensFollower.next(isGlobal, window.location.hash, lens.host);
      if (next !== undefined) lens.select(next);
      const address = lensAddressRewrite(isGlobal, window.location.hash, lens.host);
      if (address !== null) history.replaceState(history.state, "", address);
    });
  });

  // The control: select, then rewrite the current address in place (no
  // reload) so it can be shared.
  function selectLens(value: string): void {
    lens.select(value === "" ? null : value);
    history.replaceState(history.state, "", withLens(window.location.hash || DEFAULT_PATH, lens.host));
  }
  // The console's scope comes from the configuration, read once for every
  // page; the admin path stands in until then, or if the read fails. A
  // read that fails at start is retried once the connection to the server
  // is next seen restored (scope.config stays null until a read succeeds).
  // The same answer's text gives the configuration digest the Overview
  // compares with the last visit; no other read is made for it.
  function loadConfig(): void {
    api.getConfig().then(
      (r) => {
        scope.apply({ scope: r.scope, host: r.host, perHostStatistics: r.per_host_statistics }, r.config, r.effective_config);
        // The web server the module runs in, for the configuration snippets; older modules do not say.
        noteServerType(r.server_type);
      },
      () => {},
    );
  }
  loadConfig();
  const appVersion = import.meta.env.VITE_APP_VERSION ?? "dev";

  let sidebarOpen = $state(false);

  // At this width (a phone, or a desktop window zoomed to 200% and more) the
  // sidebar is a drawer; the stylesheet below uses the same breakpoint.
  // Closed, the drawer is off screen and inert: out of the tab order and
  // hidden from assistive technology. Open, the page behind it is inert
  // instead, so Tab stays in the drawer and the top bar.
  const drawerMedia = window.matchMedia("(max-width: 768px)");
  let drawerMode = $state(drawerMedia.matches);
  onMount(() => {
    const onChange = () => {
      drawerMode = drawerMedia.matches;
      if (!drawerMode) sidebarOpen = false;
      // The window shrank (or was zoomed) into the drawer layout with the
      // focus in the sidebar: the sidebar is now a closed, inert drawer, so
      // the focus goes to the button that opens it, not nowhere.
      else if (!sidebarOpen && navEl?.contains(document.activeElement)) menuToggle?.focus();
    };
    drawerMedia.addEventListener("change", onChange);
    return () => drawerMedia.removeEventListener("change", onChange);
  });
  let navEl = $state<HTMLElement>();
  let menuToggle = $state<HTMLButtonElement>();
  let loadedComponent = $state<Component | null>(null);
  let loadError = $state<string | null>(null);

  // Leaves the server has refused: the sidebar marks the pages that read
  // only those. A counter, so the template re-reads the registry.
  let offRevision = $state(0);
  onMount(() =>
    unavailable.subscribe(() => {
      offRevision++;
    }),
  );
  function isOff(route: { leaves?: string[]; leavesPerVhost?: string[] }): boolean {
    void offRevision;
    return unavailable.allOff(!scope.isGlobal && route.leavesPerVhost ? route.leavesPerVhost : route.leaves);
  }

  // What the top bar says about the server: answered or not (not a health check).
  let connectionView = $state<ConnectionView>(connection.view);
  let connected = $derived(connectionView.status === "connected");
  // Paused auto-refresh asks nothing, so the bar cannot say the server
  // answers (or that the console keeps trying): it says it is paused.
  // Turned back on, the state from before the pause is old news: the bar
  // says "Checking…" until the next request settles.
  let autoOn = $state(autoRefreshOn());
  let checking = $state(false);
  let checks = 0;
  onMount(() =>
    onAutoRefreshChange((on) => {
      autoOn = on;
      const ticket = ++checks;
      checking = on;
      if (on)
        void connection.next().then(() => {
          if (ticket === checks) checking = false;
        });
    }),
  );
  let neutral = $derived(!autoOn || checking);
  // Answering, but not the statistics every data page reads: partly connected, in the warning colour.
  let partly = $derived(connected && connectionView.notAnswering.length > 0);
  let stateWord = $derived(
    !autoOn
      ? "Paused"
      : checking
        ? "Checking…"
        : partly
          ? partlyConnectedText(connectionView.notAnswering)
          : connected
            ? "Connected"
            : TERMS.notConnected,
  );
  // The console's scope, in the top bar and at the head of the drawer.
  let scopeLabel = $derived(scope.isGlobal ? "Whole server" : scope.host || "This host");
  // On a per-host console the chip leads to the whole-server console, unless that refuses visitors here.
  let scopeHref = $derived(scopeChipHref(scope.isGlobal, globalConsoleHref(api.basePath, ""), wholeServerReach.state));
  // A long host name is cut short in the chip: its title keeps the whole name.
  let scopeLinkTitle = $derived(`${scopeLabel}\n${SCOPE_CHIP_LINK_TITLE}`);
  // What the scope means, in one sentence, in the chip that names it (and as its title for a pointer).
  let scopeMeaning = $derived(scopeExplanation(scope.isGlobal));
  let scopeTitle = $derived(`${scopeLabel}: ${scopeMeaning}`);
  // A server without an optimizer: its pages stay listed, under a muted heading.
  let noOptimizer = $state(false);
  onMount(() =>
    optimizerPresence.subscribe((p) => {
      noOptimizer = p === "none";
    }),
  );
  onMount(() =>
    connection.subscribe((v) => {
      connectionView = v;
      if (scope.config === null && v.status === "connected" && v.lastAnsweredAt !== null) {
        loadConfig();
      }
    }),
  );

  // Load the page for the current hash (a new query on the same page loads
  // it afresh). Every navigation counts, also one to the address the router
  // last read: a page's own controls rewrite the address in place
  // (view-address.ts), and following a link back to the earlier address
  // must still mount the page from it (router.navigations). Only the most
  // recent navigation may show its page -- a slower load must not replace a
  // later one; the tab title names the page, and after the first load focus
  // moves to the new page's heading.
  const loads = new LatestGate();
  let firstLoad = true;
  // A public whole-server console opens on the visitor view: an address
  // that names no page waits for the configuration (at most SCOPE_WAIT_MS)
  // before its first page loads, and goes there when the console is public
  // and covers the whole server. A public per-host console opens on its
  // Overview, which leads with the figure that fits the host. Any page named
  // in the address opens as asked.
  let landing: Promise<void> | null = landedBare(window.location.hash) ? configAnswered(scope) : null;
  $effect(() => {
    void router.navigations;
    const route = router.currentRoute;
    const ticket = loads.begin();
    if (landing !== null) {
      const waiting = landing;
      landing = null;
      void waiting.then(() => {
        if (!loads.isCurrent(ticket)) return;
        if (scope.publicByConfig && scope.isGlobal) window.location.replace(SHOWCASE_PATH);
        else loadPage(route, ticket);
      });
      return;
    }
    loadPage(route, ticket);
  });

  function loadPage(route: Route, ticket: number): void {
    // Every navigation closes the phone's drawer, however it was made
    // (link tap, keyboard shortcut, back/forward).
    sidebarOpen = false;
    loadedComponent = null;
    loadError = null;
    document.title = pageTitle(route.title ?? route.label, CONSOLE_TITLE);
    route.component().then(
      async (mod) => {
        if (!loads.isCurrent(ticket)) return;
        loadedComponent = mod.default;
        if (firstLoad) {
          firstLoad = false;
          return;
        }
        await tick();
        focusPageHeadingAfterNavigation();
      },
      (err) => {
        if (loads.isCurrent(ticket)) loadError = err?.message ?? String(err);
      },
    );
  }

  function pageHeading(): HTMLElement | null {
    // A page may name a heading further down (a section= link): it takes the
    // focus, and the browser brings it into view.
    const heading =
      document.querySelector<HTMLElement>("main [data-page-focus]") ??
      document.querySelector<HTMLElement>("main h1") ??
      document.getElementById("main");
    if (heading !== null && !heading.hasAttribute("tabindex")) heading.setAttribute("tabindex", "-1");
    return heading;
  }

  /** The skip link: the user asked for it, so the usual focus ring rules apply. */
  async function focusPageHeading(): Promise<void> {
    if (sidebarOpen) {
      // The page is inert behind an open drawer: close it first.
      sidebarOpen = false;
      await tick();
    }
    pageHeading()?.focus();
  }

  /** After a navigation: the console moves focus, so no focus box (programmatic-focus.ts). */
  function focusPageHeadingAfterNavigation(): void {
    const heading = pageHeading();
    if (heading === null) return;
    markProgrammaticFocus(heading);
    heading.focus();
  }

  /** Opens the drawer with the focus on the current page's link. */
  async function openDrawer(): Promise<void> {
    sidebarOpen = true;
    await tick();
    const link = navEl?.querySelector<HTMLElement>("a[aria-current='page']") ?? navEl?.querySelector<HTMLElement>("a");
    link?.focus();
  }

  /**
   * Closes the drawer. A focus that was inside it, or that a tap on the
   * backdrop has just taken away, goes back to the menu button, not
   * nowhere; Escape always returns it there.
   */
  function closeDrawerFrom(key: "pointer" | "escape"): void {
    if (!sidebarOpen) return;
    const active = document.activeElement;
    const stranded = active === null || active === document.body || (navEl?.contains(active) ?? false);
    sidebarOpen = false;
    if (key === "escape" || stranded) menuToggle?.focus();
  }

  function closeDrawer(): void {
    closeDrawerFrom("pointer");
  }

  function toggleSidebar(): void {
    if (sidebarOpen) closeDrawer();
    else void openDrawer();
  }

  /** The search shortcut: the page's search box; an open drawer closes first, as the page behind it is inert. */
  async function focusPageSearch(): Promise<void> {
    const box = () => document.querySelector<HTMLElement>("main input[type='text'], main input[type='search']");
    if (sidebarOpen && box() !== null) {
      sidebarOpen = false;
      await tick();
    }
    box()?.focus();
  }

  const shortcuts = new ShortcutReader();
  let helpOpen = $state(false);
  // Off: no key does anything (the "?" button still opens the list, where
  // they are turned back on), and the sidebar hides its hints.
  let keysOn = $state(shortcutsOn());

  function setKeysOn(on: boolean): void {
    keysOn = on;
    setShortcutsOn(on);
  }

  function isEditable(target: EventTarget | null): boolean {
    return target instanceof HTMLElement && takesTyping(target);
  }

  function onKeydown(e: KeyboardEvent): void {
    if (helpOpen) return; // the dialog handles its own keys
    if (e.key === "Escape" && drawerMode && sidebarOpen) {
      e.preventDefault();
      closeDrawerFrom("escape");
      return;
    }
    if (!keysOn) return;
    shortcuts.goKeys = goKeysFor(scope.isGlobal);
    const action = shortcuts.read(
      { key: e.key, ctrlKey: e.ctrlKey, metaKey: e.metaKey, altKey: e.altKey, editable: isEditable(e.target) },
      Date.now(),
    );
    if (action === null) return;
    e.preventDefault();
    switch (action.kind) {
      case "help":
        helpOpen = true;
        break;
      case "refresh":
        void pollers.refreshAll();
        break;
      case "search":
        void focusPageSearch();
        break;
      case "go":
        router.navigate(action.path);
        break;
    }
  }
</script>

<svelte:window onkeydown={onKeydown} />

<div class="layout">
  <!-- Topbar -->
  <header class="topbar">
    <button type="button" class="skip-link" onclick={focusPageHeading}>Skip to content</button>
    <button
      type="button"
      class="menu-toggle"
      onclick={toggleSidebar}
      aria-label="Toggle menu"
      aria-expanded={sidebarOpen}
      aria-controls="console-nav"
      bind:this={menuToggle}
    >
      <svg width="24" height="24" viewBox="0 0 24 24" fill="currentColor" aria-hidden="true">
        <path d="M3 18h18v-2H3v2zm0-5h18v-2H3v2zm0-7v2h18V6H3z" />
      </svg>
    </button>
    <span class="topbar-title">
      <a href={WEBSITE} target="_blank" rel="noopener noreferrer" class="topbar-logo-link" aria-label="{PRODUCT_DISPLAY_NAME} – visit {WEBSITE_HOST}">
        <svg class="topbar-logo" viewBox="0 0 322 36" xmlns="http://www.w3.org/2000/svg" aria-hidden="true">
          <!-- Prompt chevron -->
          <text class="logo-accent" x="0" y="30" font-family="'JetBrains Mono', 'SF Mono', 'Fira Code', monospace" font-weight="700" font-size="26">&#x276F;</text>
          <!-- Name -->
          <text x="24" y="30" font-family="Inter, system-ui, sans-serif" font-weight="700" font-size="32" fill="currentColor" letter-spacing="-1.2" textLength="284" lengthAdjust="spacingAndGlyphs">{PRODUCT_NAME}</text>
          <!-- Blinking cursor -->
          <rect class="logo-accent logo-cursor" x="312" y="6" width="2.5" height="28" rx="1"/>
        </svg>
      </a>
      <span class="topbar-subtitle">
        <span class="topbar-version" title={appVersion}>{moduleTag(appVersion)}</span>
      </span>
      <span class="topbar-tools">
        <!-- Whether the server answers: a dot and a word; announced when it
             changes. On a phone the word is hidden and names the dot. -->
        <span class="topbar-status" class:status-partly={partly && autoOn && !checking} role="status" data-testid="connection-pill">
          <span class="status-dot" class:status-dot-bar-ok={!neutral && connected && !partly} class:status-dot-bar-warning={!neutral && (!connected || partly)} class:status-dot-bar-paused={neutral} class:status-dot-square={neutral}></span>
          <span class="topbar-status-word" data-testid="connection-state">{stateWord}</span>
          <!-- On a phone a partial connection is one short word; a screen reader still hears the sentence above. -->
          {#if partly}<span class="topbar-status-short" aria-hidden="true" data-testid="connection-state-short">Partial</span>{/if}
        </span>
        <!-- Whose figures this console shows: the whole server, or one host. -->
        {#if scopeHref !== null}
          <a class="topbar-chip topbar-chip-link" data-testid="console-scope" href={scopeHref} title={scopeLinkTitle}><span class="visually-hidden">{"Scope: "}</span>{scopeLabel}<span class="visually-hidden">{SCOPE_CHIP_LINK_SUFFIX}</span></a>
        {:else}
          <span class="topbar-chip" data-testid="console-scope" title={scopeTitle}><span class="visually-hidden">{"Scope: "}</span>{scopeLabel}<span class="visually-hidden">{`. ${scopeMeaning}`}</span></span>
        {/if}
      </span>
    </span>
    {#if scope.isGlobal}
      <span class="topbar-lens">
        <HostLensSelect id="host-lens-top" testid="host-lens" host={lens.host} options={lens.options} listRead={lens.listRead} applied={router.currentRoute.hostAware === true} onselect={selectLens} />
      </span>
    {/if}
    <!-- At the right edge, apart from the scope chip: it is about the keyboard, not the scope. -->
    <button type="button" class="shortcuts-button" onclick={() => (helpOpen = true)} aria-label="Keyboard shortcuts" title={keysOn ? "Keyboard shortcuts (?)" : "Keyboard shortcuts (off)"}>?</button>
  </header>

  <!-- Sidebar -->
  <nav
    class="sidebar"
    class:open={sidebarOpen}
    id="console-nav"
    aria-label="Console pages"
    inert={drawerMode && !sidebarOpen}
    bind:this={navEl}
  >
    <div class="drawer-scope">
      {#if scopeHref !== null}
        <a class="drawer-chip drawer-chip-link" href={scopeHref} title={scopeLinkTitle}>{scopeLabel}<span class="visually-hidden">{SCOPE_CHIP_LINK_SUFFIX}</span></a>
      {:else}
        <span class="drawer-chip" title={scopeTitle}>{scopeLabel}</span>
      {/if}
      {#if scopeHref === null}
        <!-- A phone has no pointer to rest on the chip: the scope's meaning is said under it. -->
        <span class="drawer-scope-note" data-testid="drawer-scope-note">{scopeMeaning}</span>
      {/if}
      <span class="drawer-status" data-testid="drawer-connection"><span class="status-dot" class:status-dot-ok={!neutral && connected && !partly} class:status-dot-warning={!neutral && (!connected || partly)} class:status-dot-square={neutral}></span>{stateWord}</span>
      {#if scope.isGlobal}
        <HostLensSelect id="host-lens-drawer" testid="host-lens-drawer" host={lens.host} options={lens.options} listRead={lens.listRead} applied={router.currentRoute.hostAware === true} onselect={selectLens} />
      {/if}
    </div>
    {#each NAV_GROUPS as group (group.id)}
      {#if group.label}
        <p class="nav-group-label" id="nav-group-{group.id}">{group.label}</p>
      {/if}
      <ul class="nav-list" aria-labelledby={group.label ? `nav-group-${group.id}` : undefined}>
        {#each routes.filter((r) => r.group === group.id && r.hidden !== true && (r.globalOnly !== true || scope.isGlobal)) as route (route.path)}
          {@const hint = keysOn ? navKeyHint(route.path, scope.isGlobal) : null}
          {@const active = isNavActive(route, router.path, routes, scope.isGlobal)}
          {@const off = isOff(route)}
          <li class="nav-row">
            <a
              class="nav-item"
              class:active
              data-testid="nav-{route.navId ?? route.path.slice(2).replace(/\W+/g, '-')}"
              href={withLens(route.path, lensHost)}
              aria-current={active ? "page" : undefined}
              aria-describedby={off ? `nav-off-${route.path.slice(2).replace(/\W+/g, "-")}` : undefined}
              onclick={closeDrawer}
            >{route.label}{#if route.path === DEFAULT_PATH && findings.actionCount > 0}<span
                  class="nav-count"
                  data-testid="nav-findings-count"
                  aria-hidden="true">{findings.actionCount}</span><span class="visually-hidden">, {findingsCountText(findings.actionCount)}</span>{/if}</a>
            <!-- The hint sits beside the link, not in it: the link's name stays the page's name. -->
            {#if route.path === "#/optimizer" && noOptimizer}
              <!-- A server without an optimizer: its page stays listed, marked. -->
              <span class="nav-off" data-testid="nav-optimizer-off">not configured</span>
            {:else if off}
              <span class="nav-off" aria-hidden="true">off</span>
              <span class="visually-hidden" id="nav-off-{route.path.slice(2).replace(/\W+/g, '-')}">Turned off on this console</span>
            {:else if hint}<span class="nav-key" aria-hidden="true">{hint}</span>{/if}
          </li>
        {/each}
        <!-- Pages the server renders itself: plain same-tab anchors, no hash route. -->
        {#each SERVER_PAGE_LINKS.filter((l) => l.group === group.id) as link (link.leaf)}
          <li class="nav-row">
            <a class="nav-item" href={serverPageHref(api.basePath, link.leaf)} onclick={closeDrawer}>{link.label}</a>
          </li>
        {/each}
      </ul>
    {/each}
  </nav>

  <!-- Backdrop for mobile sidebar -->
  {#if sidebarOpen}
    <div class="backdrop" onclick={closeDrawer} role="presentation"></div>
  {/if}

  <!-- Main content -->
  <main class="content" id="main" tabindex="-1" inert={drawerMode && sidebarOpen}>
    <ConnectionBanner />
    <!-- On a phone the host filter is in the drawer, so the page says it does not apply; a wider window says so beside the control. -->
    {#if drawerMode && lensHost !== null && router.currentRoute.hostAware !== true}
      <p class="lens-note" data-testid="lens-note">
        {TERMS.hostFilter} {lensHost}: this page has no per-host figures, so it shows the whole server.
      </p>
    {/if}
    {#if loadError}
      <LoadError error={loadError} noun="this page" />
    {:else if loadedComponent}
      {@const Page = loadedComponent}
      <Page />
    {:else}
      <p class="loading">{TERMS.loading}</p>
    {/if}
  </main>
  <ShortcutHelp open={helpOpen} onclose={() => (helpOpen = false)} isGlobal={scope.isGlobal} on={keysOn} onchange={setKeysOn} />
</div>

<style>
  .layout {
    display: grid;
    grid-template-areas:
      "topbar topbar"
      "sidebar content";
    grid-template-columns: var(--ps-sidebar-width) 1fr;
    grid-template-rows: var(--ps-topbar-height) 1fr;
    min-height: 100vh;
    min-height: 100dvh;
  }

  /* One rhythm across the top bar: groups (the logo, the version line, the
     console label with the shortcuts button, the host lens) sit
     --ps-space-md apart, items within a group --ps-space-sm, and the bar's
     side padding is the content's, so their edges line up. */
  /* min-width: the bar never widens the page; its parts give way (the
     scope chip first) instead. */
  .topbar {
    grid-area: topbar;
    min-width: 0;
    display: flex;
    align-items: center;
    gap: var(--ps-space-md);
    padding: 0 var(--ps-gutter);
    background: var(--ps-topbar-bg);
    color: var(--ps-topbar-fg);
    position: sticky;
    top: 0;
    z-index: 10;
  }

  .topbar-title {
    display: flex;
    align-items: center;
    gap: var(--ps-space-md);
    font-size: var(--ps-font-size-lg);
    font-weight: 500;
    min-width: 0;
  }

  .topbar-logo-link {
    display: flex;
    align-items: center;
    /* The logo is 20 px tall; the link is a 24 px target (WCAG 2.5.8). */
    min-height: 24px;
    text-decoration: none;
    color: inherit;
    border-radius: var(--ps-border-radius);
    transition: opacity 0.15s ease;
    flex-shrink: 0;
  }

  .topbar-logo-link:hover {
    opacity: 0.85;
  }

  .topbar-logo {
    height: 20px;
    width: auto;
  }

  .logo-accent {
    fill: var(--ps-topbar-accent);
  }

  /* The cursor blinks three times, then stays. */
  .logo-cursor {
    opacity: 0.9;
    animation: blink 1.2s ease-in-out 3;
  }

  @keyframes blink {
    0%, 100% { opacity: 0.9; }
    50% { opacity: 0; }
  }

  @media (prefers-reduced-motion: reduce) {
    .logo-cursor {
      animation: none;
      opacity: 0.9;
    }
  }

  .topbar-subtitle {
    display: inline-flex;
    align-items: center;
    gap: var(--ps-space-sm);
    font-family: var(--ps-font-mono);
    font-size: var(--ps-font-size-xs);
    font-weight: 600;
    color: var(--ps-topbar-fg-muted);
    white-space: nowrap;
  }

  .topbar-version {
    font-weight: 700;
  }

  .topbar-tools {
    display: inline-flex;
    align-items: center;
    gap: var(--ps-space-sm);
    min-width: 0;
  }

  /* The connection state: the dot carries it in colour, the word in words. */
  .topbar-status {
    display: inline-flex;
    align-items: center;
    flex-shrink: 0;
    font-size: var(--ps-font-size-xs);
    font-weight: 600;
    white-space: nowrap;
  }

  .topbar-status-short {
    display: none;
  }

  .shortcuts-button {
    flex-shrink: 0;
    width: 1.75rem;
    height: 1.75rem;
    border: 1px solid rgba(255, 255, 255, 0.4);
    border-radius: 50%;
    background: none;
    color: inherit;
    font-weight: 600;
    cursor: pointer;
  }

  .topbar-lens {
    margin-left: auto;
    flex-shrink: 1;
    min-width: 0;
  }

  /* The right edge: after the host filter, or alone where there is none. */
  .topbar > .shortcuts-button {
    margin-left: auto;
  }

  .topbar-lens + .shortcuts-button {
    margin-left: 0;
  }

  .lens-note {
    margin: 0 0 var(--ps-space-md);
    padding: var(--ps-space-xs) var(--ps-space-sm);
    border-left: 3px solid var(--ps-primary);
    background: var(--ps-bg-secondary);
    color: var(--ps-text-secondary);
    font-size: var(--ps-font-size-sm);
  }

  .menu-toggle {
    display: none;
    background: none;
    border: none;
    color: inherit;
    cursor: pointer;
    padding: var(--ps-space-xs);
    border-radius: var(--ps-border-radius);
  }

  .menu-toggle:hover {
    background: rgba(255, 255, 255, 0.1);
  }

  /* The sidebar's band always runs from the top bar to the bottom of the
     window, on a short page, anywhere on a long one and while a page is
     loading: it is exactly one window tall (the dynamic viewport where the
     browser knows it) and stays put while the content scrolls; links that
     do not fit scroll inside it. */
  .sidebar {
    grid-area: sidebar;
    background: var(--ps-bg-secondary);
    border-right: 1px solid var(--ps-border-light);
    overflow-y: auto;
    padding: var(--ps-space-sm) 0;
    position: sticky;
    top: var(--ps-topbar-height);
    height: calc(100vh - var(--ps-topbar-height));
    height: calc(100dvh - var(--ps-topbar-height));
    align-self: start;
  }

  .drawer-scope {
    display: none;
  }

  .nav-list {
    list-style: none;
  }

  /* The link spans the whole row, so its highlight (current page, hover)
     covers the shortcut hint too; the hint sits over the link's right
     padding and lets pointer events through to it. */
  .nav-row {
    position: relative;
  }

  /* Room for the widest hint ("g o") at the hint's own size. */
  .nav-row .nav-item {
    padding-right: calc(var(--ps-space-md) + 3em);
  }

  /* The shortcut hints show while the pointer or the focus is in the
     sidebar, at the labels' own secondary colour: quiet without dimming. */
  .nav-key {
    visibility: hidden;
    position: absolute;
    top: 50%;
    right: var(--ps-space-md);
    transform: translateY(-50%);
    font-family: var(--ps-font-mono);
    font-size: var(--ps-font-size-xs);
    color: var(--ps-text-secondary);
    white-space: nowrap;
    pointer-events: none;
  }

  .sidebar:hover .nav-key,
  .sidebar:focus-within .nav-key {
    visibility: visible;
  }

  /* The count of findings that need action, beside a page's link. */
  .nav-count {
    margin-inline-start: 0.5em;
    padding: 0 0.45em;
    border: 1px solid transparent;
    border-radius: 999px;
    background: var(--ps-warning);
    color: var(--ps-warning-contrast-text);
    font-size: 0.75rem;
    font-weight: 600;
  }

  /* A page the server has turned off: still listed, quieter. */
  .nav-off {
    position: absolute;
    top: 50%;
    right: var(--ps-space-md);
    transform: translateY(-50%);
    font-size: var(--ps-font-size-xs);
    color: var(--ps-text-secondary);
    font-style: italic;
    pointer-events: none;
  }

  .nav-item {
    display: block;
    position: relative;
    width: 100%;
    padding: var(--ps-space-sm) var(--ps-space-lg);
    background: none;
    border: none;
    color: var(--ps-text-secondary);
    font-family: var(--ps-font-family);
    font-size: var(--ps-font-size-sm);
    text-align: left;
    text-decoration: none;
    cursor: pointer;
    transition: background 0.15s, color 0.15s;
  }

  .nav-item:hover {
    background: var(--ps-surface-hover);
    color: var(--ps-text);
  }

  /* A row spans the sidebar from edge to edge, and the sidebar scrolls, so
     it clips what a row draws outside its box: the focus ring is drawn
     inside the row, whole. */
  .nav-item:focus-visible {
    outline-offset: -2px;
  }

  /* The current page keeps the weight of the others: a bolder name would
     be wider, wrap, and move the rows below it. Colour, fill and the bar
     mark it. */
  .nav-item.active {
    color: var(--ps-primary);
    background: var(--ps-primary-light);
  }

  /* The current page is marked by a shape as well as a colour: a bar at
     the row's leading edge, in the row's text colour. It is drawn inside
     the link, so the highlight still spans the row from edge to edge. */
  .nav-item.active::before {
    content: "";
    position: absolute;
    inset-block: 0;
    inset-inline-start: 0;
    width: 3px;
    background: currentColor;
  }

  .skip-link {
    position: absolute;
    left: -9999px;
    top: 0;
  }

  .skip-link:focus {
    left: var(--ps-space-sm);
    top: var(--ps-space-sm);
    z-index: 30;
    padding: var(--ps-space-xs) var(--ps-space-md);
    border: 2px solid var(--ps-primary);
    border-radius: var(--ps-border-radius);
    background: var(--ps-bg);
    color: var(--ps-text);
  }

  .nav-group-label {
    margin: var(--ps-space-md) 0 var(--ps-space-xs);
    padding: 0 var(--ps-space-lg);
    font-size: var(--ps-font-size-xs);
    font-weight: 600;
    letter-spacing: 0.05em;
    text-transform: uppercase;
    color: var(--ps-text-secondary);
  }

  .content {
    grid-area: content;
    /* A grid item may not be narrower than its content by default; without
       this a wide table widens the whole page instead of scrolling. */
    min-width: 0;
    padding: var(--ps-gutter);
  }

  /* The top bar's band is dark in both schemes: its focus ring is the
     top-bar foreground. */
  .topbar :focus-visible {
    outline-color: var(--ps-topbar-fg);
  }

  /* The scope chip as a link (a per-host console): underlined, more so when pointed at. */
  /* A link chip is a target: at least 24 px tall, the text still cut short
     with an ellipsis. Its hidden suffix is placed, and clipped, inside it. */
  .topbar-chip-link,
  .drawer-chip-link {
    position: relative;
    display: inline-block;
    vertical-align: middle;
    line-height: 20px;
    padding-block: 2px;
    text-decoration: underline;
    text-underline-offset: 2px;
  }

  .topbar-chip-link:hover,
  .drawer-chip-link:hover {
    text-decoration-thickness: 2px;
  }

  .backdrop {
    display: none;
  }

  /* Up to 900 px the host filter takes the version's room: the version
     stays on the About page, as on a phone. */
  @media (max-width: 900px) {
    .topbar:has(.topbar-lens) .topbar-subtitle {
      display: none;
    }
  }

  @media (max-width: 768px) {
    .nav-key {
      display: none;
    }

    /* The phone's top bar keeps its compact spacing. */
    .topbar {
      gap: var(--ps-space-sm);
      padding: 0 var(--ps-space-md);
    }

    .topbar-title,
    .topbar-tools {
      gap: var(--ps-space-xs);
    }

    .layout {
      grid-template-columns: 1fr;
      grid-template-areas:
        "topbar"
        "content";
    }

    .menu-toggle {
      display: block;
    }

    .topbar-subtitle {
      display: none;
    }

    /* The bar keeps the dot and a short word beside it, cut with an
       ellipsis when long; the drawer's head says it in full. */
    .topbar-status-word {
      max-width: 6.5rem;
      overflow: hidden;
      text-overflow: ellipsis;
      white-space: nowrap;
      font-size: var(--ps-font-size-xs);
    }

    .topbar-status .status-dot {
      margin: 0 0.3em 0 var(--ps-space-xs);
    }
    /* The pill gives way before the help button, never runs under it. */
    .topbar-status {
      flex-shrink: 1;
      min-width: 0;
    }
    .topbar-status.status-partly .topbar-status-word {
      position: absolute;
      width: 1px;
      height: 1px;
      overflow: hidden;
      clip: rect(0 0 0 0);
    }
    .topbar-status.status-partly .topbar-status-short {
      display: inline;
      font-size: var(--ps-font-size-xs);
    }

    /* The drawer: everything below the top bar, from top to bottom. */
    .sidebar {
      position: fixed;
      top: var(--ps-topbar-height);
      left: 0;
      bottom: 0;
      height: auto;
      align-self: stretch;
      width: var(--ps-sidebar-width);
      z-index: 20;
      transform: translateX(-100%);
    }

    .topbar-lens {
      display: none;
    }

    .drawer-scope {
      display: flex;
      align-items: center;
      flex-wrap: wrap;
      gap: var(--ps-space-sm);
      padding: var(--ps-space-sm) var(--ps-space-lg);
      border-bottom: 1px solid var(--ps-border-light);
    }

    .drawer-scope-note {
      flex-basis: 100%;
      font-size: var(--ps-font-size-xs);
      color: var(--ps-text-secondary);
    }

    .drawer-status {
      font-size: var(--ps-font-size-xs);
      color: var(--ps-text-secondary);
    }

    .drawer-chip {
      font-size: var(--ps-font-size-xs);
      font-weight: 600;
      padding: 2px var(--ps-space-sm);
      border-radius: 999px;
      background: var(--ps-primary-light);
      color: var(--ps-primary);
      max-width: 100%;
      overflow: hidden;
      text-overflow: ellipsis;
      white-space: nowrap;
    }

    .sidebar.open {
      transform: translateX(0);
    }

    .backdrop {
      display: block;
      position: fixed;
      inset: 0;
      top: var(--ps-topbar-height);
      background: rgba(0, 0, 0, 0.3);
      z-index: 15;
    }
  }

  /* In dark mode the page behind an open drawer is dimmed further and the
     drawer casts a shadow, so its edge reads against the dark page. */
  /* Too narrow for the word: the dot stays, and the word still names it
     to assistive technology. */
  @media (max-width: 359px) {
    .topbar-status-word {
      position: absolute;
      width: 1px;
      height: 1px;
      overflow: hidden;
      clip-path: inset(50%);
      white-space: nowrap;
    }
  }

  @media (max-width: 768px) and (prefers-color-scheme: dark) {
    .backdrop {
      background: rgba(0, 0, 0, 0.6);
    }

    .sidebar.open {
      box-shadow: var(--ps-shadow-lg);
    }
  }

  /* The drawer slides only for a reader who has not asked for less motion. */
  @media (max-width: 768px) and (prefers-reduced-motion: no-preference) {
    .sidebar {
      transition: transform 0.2s ease;
    }
  }

  /* On the narrowest phones the logo and the scope chip can no longer
     coexist: the chip gives way to the drawer's head, which names the scope. */
  @media (max-width: 430px) {
    .topbar-chip {
      display: none;
    }
  }
</style>

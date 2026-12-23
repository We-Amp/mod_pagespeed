// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.

/**
 * The console's findings, kept by the shell for every page.
 *
 * One tracker per browser tab, fed by samples wherever they come from: on
 * the Overview its own 5 s poll is the findings poll (the shell reads
 * nothing there); on every other page the shell takes a sample every 30 s,
 * and a leaf a page answered within that interval is not asked again (the
 * client's per-URL answer stamps). Every admin leaf of the optimizer allows
 * one request at a time, so each extra reader costs every other visitor.
 *
 * Acknowledgements are remembered across page loads (finding-acks.ts) until
 * the finding's condition clears; the comparison with the last visit runs
 * once per page open (last-visit.ts).
 */

import { onDestroy } from "svelte";
import {
  ALERT_RULES,
  AlertTracker,
  needsAction,
  OVERVIEW_SAMPLE_MS,
  RATE_ALERT_HOLD_MS,
  RATE_ALERT_HOLD_SLOW_MS,
  SEED_WINDOW_MS,
  SEEDED_COUNTERS,
  type ActiveAlert,
  type AlertSnapshot,
  type EarlierFinding,
} from "$lib/alerts";
import { type AdminApiClient, HISTORY_READ_MARK, isUnavailable } from "$lib/api/client";
import { autoRefreshOn, onAutoRefreshChange } from "$lib/api/auto-refresh";
import { Poller } from "$lib/api/poller";
import type { ConsoleResponse } from "$lib/api/types";
import { createAckStore } from "$lib/utils/finding-acks";
import {
  FINDINGS_INTERVAL_MS,
  logReadings,
  seedPlan,
  sharedReads,
  type SeedConditions,
} from "$lib/utils/findings";
import { VisitOnce } from "$lib/utils/last-visit";
import { htmlCacheBreakerView, htmlCacheMode } from "$lib/utils/html-cache";
import { sampleOverview, toSnapshot, type OverviewSample } from "$lib/utils/overview";

function sessionMark(): boolean {
  try {
    return sessionStorage.getItem(HISTORY_READ_MARK) !== null;
  } catch {
    return false;
  }
}

/** What the findings know of the HTML cache breaker (AlertSnapshot.breaker). */
type BreakerReading = AlertSnapshot["breaker"];

/** The tab's findings: one tracker, its state for the pages, and the shell's off-Overview sampler. */
export class Findings {
  readonly tracker: AlertTracker;
  /** One comparison with the last visit per page open, kept when the Overview is opened again. */
  readonly visit = new VisitOnce();
  alerts = $state.raw<ActiveAlert[]>([]);
  acknowledged = $state.raw<ActiveAlert[]>([]);
  earlier = $state.raw<EarlierFinding[]>([]);
  /** The last sample's message-log read failed: findings are then unavailable, never "none". */
  logUnavailable = $state(false);
  /** ... because the server has turned the message log off (a state, not a fault). */
  logOff = $state(false);
  /** The statistics log seeded a finding's history. */
  seeded = $state(false);
  /** Active findings that need action and are not acknowledged. */
  actionCount = $derived(this.alerts.filter(needsAction).length);
  /** The last snapshot, whoever took it (a transient read carries its blocks forward). */
  last: AlertSnapshot | null = null;
  /** What the console knows of its configuration (the shell's scope); unset in a bare service. */
  private console: { configText: string | null; publicByConfig: boolean; configRead?: Promise<void>; isGlobal?: boolean; host?: string } | null = null;
  /** daemon_html_serve_unavailable at the first sample that had it. */
  private serveUnavailableAtOpen: number | null = null;

  constructor(tracker: AlertTracker = new AlertTracker(ALERT_RULES, RATE_ALERT_HOLD_MS, createAckStore())) {
    this.tracker = tracker;
    this.alerts = tracker.visible();
    this.acknowledged = tracker.acknowledged();
  }

  /** Read the configuration from here on (the shell's scope: its text, whether it is public, and its first answer). */
  bind(console: { configText: string | null; publicByConfig: boolean; configRead?: Promise<void>; isGlobal?: boolean; host?: string }): void {
    this.console = console;
  }

  /**
   * The HTML cache breaker for the findings: read only while the configured
   * HTML cache mode is not off, and at most once per findings interval
   * (a page's answer within it is reused). A failed read is null. While
   * the configuration has not answered yet, it waits for that answer, but no
   * longer than `within` (the rest of the sample), so the first verdict is
   * not given without the breaker.
   */
  async readBreaker(api: AdminApiClient, within?: Promise<unknown>): Promise<BreakerReading> {
    const read = this.console?.configRead;
    if (this.console?.configText === null && read !== undefined && within !== undefined) {
      await Promise.race([read, within.then(() => undefined, () => undefined)]);
    }
    const mode = htmlCacheMode({ effective_config: this.console?.configText ?? null });
    if (mode === null || mode === "off") return undefined;
    const hit = api.recentReply<unknown>("/html_cache_breaker", FINDINGS_INTERVAL_MS);
    if (hit !== undefined) return "error" in hit ? null : (htmlCacheBreakerView(hit.data) ?? "armed");
    return api.getHtmlCacheBreaker().then(
      (answer) => htmlCacheBreakerView(answer) ?? "armed",
      () => null,
    );
  }

  /** Book one sample; returns its snapshot. */
  record(
    sample: OverviewSample,
    buildStamp: string,
    holdMs: number,
    carry: AlertSnapshot | null = this.last,
    breaker: BreakerReading = undefined,
    sampleMs: number = OVERVIEW_SAMPLE_MS,
  ): AlertSnapshot {
    const snap = toSnapshot(sample, carry, buildStamp);
    if (this.serveUnavailableAtOpen === null && snap.module !== null) {
      const v = snap.module.daemon_html_serve_unavailable;
      if (typeof v === "number") this.serveUnavailableAtOpen = v;
    }
    snap.breaker = breaker;
    snap.publicByConfig = this.console?.publicByConfig === true;
    // A per-host console names its host: the whole server's log is read for it.
    snap.scopeHost = this.console?.isGlobal === false && this.console.host ? this.console.host : null;
    // The configuration lists only the options that are set.
    const config = this.console?.configText ?? "";
    snap.hostLoadsRulePack = config.trim() === "" ? undefined : /\bRulePackFile\b/.test(config);
    snap.serveUnavailableAtOpen = this.serveUnavailableAtOpen;
    if (snap.daemon !== "transient" || this.last === null) this.last = snap;
    this.alerts = this.tracker.evaluate(snap, sample.at, holdMs, sampleMs);
    this.refresh();
    this.logUnavailable = snap.messages === null;
    this.logOff = sample.messages !== undefined && !sample.messages.ok && isUnavailable(sample.messages.error);
    return snap;
  }

  acknowledge(id: string): void {
    this.tracker.acknowledge(id);
    this.alerts = this.tracker.visible();
    this.refresh();
  }

  unacknowledge(id: string): void {
    this.tracker.unacknowledge(id);
    this.alerts = this.tracker.visible();
    this.refresh();
  }

  /**
   * Seed from the statistics log once per browser session, on the
   * whole-server console only and never on a public one (seedPlan). A busy
   * or failed read is no seed, never retried.
   */
  async seed(api: AdminApiClient, c: Omit<SeedConditions, "historyReadThisSession" | "reusable">, now = Date.now): Promise<void> {
    const plan = seedPlan({ ...c, historyReadThisSession: sessionMark(), reusable: api.latestHistoryAnswer() });
    if (plan === "none") return;
    let body: ConsoleResponse | undefined = api.latestHistoryAnswer();
    if (plan === "read") {
      const end = now();
      try {
        body = await api.getGraphs({ start: end - SEED_WINDOW_MS, end }, SEEDED_COUNTERS);
      } catch {
        return;
      }
    }
    if (this.tracker.seed(logReadings(body), now())) {
      this.seeded = true;
      this.refresh();
    }
  }

  /**
   * The shell's sampler: every FINDINGS_INTERVAL_MS while auto-refresh is on
   * and the tab is shown, except on the Overview (`onOverview`), which feeds
   * the findings itself. Call during the shell's initialisation.
   */
  startSampler(api: AdminApiClient, buildStamp: string, onOverview: () => boolean): void {
    // The first tick after a start is a page's own: the page reads at once,
    // and the shell's first sample waits one interval.
    let waiting = true;
    const poller = new Poller(async () => {
      if (waiting) {
        waiting = false;
        return null;
      }
      if (onOverview()) return null;
      const sampling = sampleOverview(sharedReads(api, FINDINGS_INTERVAL_MS));
      const [sample, breaker] = await Promise.all([sampling, this.readBreaker(api, sampling)]);
      this.record(sample, buildStamp, RATE_ALERT_HOLD_SLOW_MS, this.last, breaker, FINDINGS_INTERVAL_MS);
      // A failing server is asked less often: the poller backs off. A leaf
      // the server has turned off is not a failure: the sampler keeps going.
      if (!sample.module.ok && !isUnavailable(sample.module.error)) throw sample.module.error;
      return null;
    }, { intervalMs: FINDINGS_INTERVAL_MS });
    const start = (): void => {
      waiting = true;
      poller.start();
    };
    if (autoRefreshOn()) start();
    const unfollow = onAutoRefreshChange((on) => (on ? start() : poller.stop()));
    onDestroy(() => {
      unfollow();
      poller.dispose();
    });
  }

  private refresh(): void {
    this.acknowledged = this.tracker.acknowledged();
    this.earlier = this.tracker.earlier();
  }
}

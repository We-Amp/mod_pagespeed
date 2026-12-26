// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.

import { HostSet, LENS_STORAGE_KEY, normalizeLensHost, saveLens } from "$lib/utils/host-lens";

/**
 * The console's host lens: the host the whole-server console narrows its
 * per-host views to (null: all hosts) and the hosts it has seen. Pages
 * report hosts from inside their fetchers (observe) and hear about a new
 * selection through onChange -- a plain callback, never an $effect.
 */
export class HostLens {
  host = $state<string | null>(null);
  known = $state.raw<string[]>([]);
  /** The shell's one read of the host list has answered (an empty list then means none seen). */
  listRead = $state(false);
  readonly #hosts = new HostSet();
  readonly #listeners = new Set<(host: string | null) => void>();
  readonly #storageKey: string;

  /** `storageKey`: this console's own key (lensStorageKey). */
  constructor(initial: string | null, storageKey: string = LENS_STORAGE_KEY) {
    this.host = normalizeLensHost(initial);
    this.#storageKey = storageKey;
  }

  /** Selects one host, or all hosts with null, and remembers it. A value outside the grammar is ignored. */
  select(value: string | null): void {
    const host = value === null ? null : normalizeLensHost(value);
    if (value !== null && host === null) return;
    if (host === this.host) return;
    this.host = host;
    saveLens(host, undefined, this.#storageKey);
    for (const fn of this.#listeners) fn(host);
  }

  /**
   * The hosts the optimizer served, as a page read them. The control offers
   * this one list on every page; a host only an index or a log line named
   * is not offered, though a link can still select one.
   */
  observe(hosts: Iterable<unknown>): void {
    if (this.#hosts.add(hosts)) this.known = this.#hosts.list();
  }

  /** The shell's read of the host list answered; its hosts were passed to observe. */
  markListRead(): void {
    this.listRead = true;
  }

  /** What the control offers: the known hosts, plus the selected one. */
  get options(): string[] {
    const host = this.host;
    return host === null || this.known.includes(host) ? this.known : [...this.known, host].sort();
  }

  /** Calls `fn` on every new selection; returns the unsubscribe (hand it to onDestroy). */
  onChange(fn: (host: string | null) => void): () => void {
    this.#listeners.add(fn);
    return () => {
      this.#listeners.delete(fn);
    };
  }
}

/** The host a page applies: the selection on the whole-server console; never on a per-vhost one. */
export function activeLensHost(scope: { isGlobal: boolean }, lens: HostLens): string | null {
  return scope.isGlobal ? lens.host : null;
}

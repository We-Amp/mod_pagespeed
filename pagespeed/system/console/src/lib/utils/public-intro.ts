// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.

/**
 * The intro card of a console its operator marked public
 * (PublicAdminAccess). The option declares intent and controls no access,
 * so the card claims nothing about who can reach the console, nor that
 * nothing can be changed from it (other controls, such as the HTML cache
 * breaker's re-arm, do not depend on purging). It says "Cache purging is
 * off" where the cache leaf says so, and offers a page only where that page
 * has something to show.
 */

/** What the configuration text says that the card depends on (it lists the options set away from their defaults). */
export interface IntroFacts {
  /** StatisticsLogging is on: Graphs has history to show. */
  statisticsLogging: boolean;
}

const isOn = (text: string, option: string): boolean => {
  const m = text.match(new RegExp(`^\\s*${option}\\b[^\\n]*?\\s(\\S+)\\s*$`, "m"));
  return m !== null && /^(true|on)$/i.test(m[1]);
};

export function introFacts(configText: string | null): IntroFacts {
  const text = configText ?? "";
  return { statisticsLogging: isOn(text, "StatisticsLogging") };
}

export interface IntroLink {
  href: string;
  label: string;
  what: string;
}

/** The pages the card points to: Savings always; Graphs with a statistics log; Optimizer status with an optimizer configured. */
export function introLinks(facts: IntroFacts, optimizerConfigured: boolean): IntroLink[] {
  const links: IntroLink[] = [{ href: "#/savings", label: "Savings", what: "what optimization saved" }];
  if (facts.statisticsLogging) links.push({ href: "#/graphs", label: "Graphs", what: "the recent hours" });
  if (optimizerConfigured) links.push({ href: "#/optimizer", label: "Optimizer status", what: "what the optimizer holds" });
  return links;
}

const DISMISS_KEY_PREFIX = "pagespeed-console:public-intro-hidden:";

function defaultStorage(): Storage | null {
  try {
    return typeof localStorage === "undefined" ? null : localStorage;
  } catch {
    return null;
  }
}

/** Whether the viewer hid the card on this console (per admin path); false when storage is unavailable. */
export function introHidden(basePath: string, storage: Storage | null = defaultStorage()): boolean {
  try {
    return storage?.getItem(DISMISS_KEY_PREFIX + basePath) === "1";
  } catch {
    return false;
  }
}

/** Remembers that the viewer hid the card; a storage failure only means it shows again next time. */
export function hideIntro(basePath: string, storage: Storage | null = defaultStorage()): void {
  try {
    storage?.setItem(DISMISS_KEY_PREFIX + basePath, "1");
  } catch {
    /* not remembered */
  }
}

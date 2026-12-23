// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.

import { openHref, type Reach } from "./whole-server-reach";

/**
 * Whether a card shows its scope chip ("whole server" / "this host"). A
 * chip is shown only where the card's scope differs from what the console
 * as a whole covers, or could be misread:
 * - on the whole-server console, only while a host lens is active, and
 *   then only on cards whose figures do not follow it (they cover the
 *   whole server);
 * - on a per-host console, only on cards whose figures cover the whole
 *   server (the optimizer's).
 * A hidden chip's text stays in the card's accessible name.
 */
export function scopeChipShown(coversWholeServer: boolean, isGlobal: boolean, lensActive: boolean): boolean {
  return coversWholeServer && (!isGlobal || lensActive);
}

/**
 * Whether the module's counters shown here cover the whole server: on the
 * whole-server console, and on a per-host console of a server that keeps no
 * per-host statistics (`per_host_statistics` false), whose counters are the
 * server's.
 */
export function moduleCountsWholeServer(isGlobal: boolean, perHostStatistics: boolean | undefined): boolean {
  return isGlobal || perHostStatistics === false;
}

/**
 * What the console's scope means, in one sentence after the chip's name.
 * It is part of the chip's text (visually hidden in the top bar, shown in
 * the phone drawer), so keyboard, touch and screen-reader users get it
 * too, not only a pointer that rests on the chip.
 */
export function scopeExplanation(isGlobal: boolean): string {
  return isGlobal
    ? "The figures cover every site this web server serves."
    : "The figures are this host's; a card marked whole server covers every site.";
}

/** The top bar's scope chip as a link: what it says when pointed at. */
export const SCOPE_CHIP_LINK_TITLE = "Open the whole-server console";

/** The same, after the chip's text, for touch, keyboard and screen-reader users (the title is a hover only). */
export const SCOPE_CHIP_LINK_SUFFIX = " — open the whole-server console";

/**
 * Where the console's own scope chip (top bar, head of the drawer) leads:
 * on a per-host console, to the whole-server console next to it; null on
 * the whole-server console, where the admin path is renamed (no address to
 * build), or where the whole-server console refuses visitors.
 */
export function scopeChipHref(isGlobal: boolean, globalHref: string | null, reach: Reach): string | null {
  return isGlobal ? null : openHref(globalHref, reach);
}

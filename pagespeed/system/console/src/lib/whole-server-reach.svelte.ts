// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.

// The tab's record of whether the whole-server console opens from here
// (lib/utils/whole-server-reach.ts says how it is read).

import { probeReach, reachProbeUrl, type Reach } from "$lib/utils/whole-server-reach";

const asked = new Set<string>();

export const wholeServerReach = $state<{ state: Reach }>({ state: "unknown" });

/** Probe once per tab for this base path; the shell calls it when it starts. */
export function checkWholeServerReach(basePath: string): void {
  const url = reachProbeUrl(basePath);
  if (url === null || asked.has(url)) return;
  asked.add(url);
  void probeReach(url, (input, init) => fetch(input, init)).then((reach) => {
    // Every page's links read this one record.
    wholeServerReach.state = reach;
  });
}

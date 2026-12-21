// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.

// The two slow reads that ride along with a page's poll, as state a page
// reads: the module's saving by host (ModuleHostSplitReader) and the
// statistics log's last day and week (RecentLogReader). A page calls
// `read` from its poll's fetcher, never awaited, so the figures do not wait
// for either; each reader decides itself how often it asks the server.

import type { SavingsByHostResponse } from "$lib/api/types";
import type { DeliveredFigure } from "$lib/utils/delivered";
import type { GraphsView } from "$lib/utils/graphs-view";
import { RecentLogReader } from "$lib/utils/headline-window";
import { ModuleHostSplitReader, type ModuleHostSplit } from "$lib/utils/module-host-savings";

/** The module's saving by host, read at most as often as ModuleHostSplitReader allows. */
export class HostSplitState {
  split = $state<ModuleHostSplit | null>(null);
  /** The whole figure read with the split: the base of its "Not split by host" row only. */
  base = $state<DeliveredFigure | null>(null);
  private readonly reader: ModuleHostSplitReader;

  constructor(read: () => Promise<SavingsByHostResponse>) {
    this.reader = new ModuleHostSplitReader(read);
  }

  /** `base` is the whole figure of the sample this is called from. */
  read(base: DeliveredFigure | null): void {
    const pending = this.reader.refresh(base);
    // A split the reader dropped (after a restart) is gone from the page now, not when the read answers.
    if (this.reader.split === null) {
      this.split = null;
      this.base = null;
    }
    void pending.then((s) => {
      this.split = s;
      this.base = this.reader.base;
    });
  }
}

/** The statistics log's last day and week, read as RecentLogReader allows. */
export class RecentLogState {
  view = $state<GraphsView | null>(null);
  /** When the last good answer came, epoch ms; 0 before one. */
  readAt = $state(0);
  /** False until the first read has answered or failed: a near-zero figure waits for it. */
  settled = $state(false);
  private readonly reader: RecentLogReader;

  constructor(read: ConstructorParameters<typeof RecentLogReader>[0]) {
    this.reader = new RecentLogReader(read);
  }

  read(): void {
    void this.reader.refresh().then(() => {
      this.view = this.reader.view;
      this.readAt = this.reader.readAt;
      this.settled = this.reader.settled;
    });
  }
}

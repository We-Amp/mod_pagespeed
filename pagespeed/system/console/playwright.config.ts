// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.

import { defineConfig } from "@playwright/test";
import { LIVE_ORIGIN } from "./e2e/support/live";

export default defineConfig({
  testDir: "./e2e",
  timeout: 30000,
  retries: 0,
  use: {
    headless: true,
  },
  projects: [
    {
      // Self-contained: admin_console.html with mocked admin endpoints
      // (e2e/support/mock-admin.ts). No server is needed. CI runs these on
      // the bundle its console-bundle job built from source; locally it is
      // whatever build.sh last wrote (or the committed snapshot).
      name: "mocked",
      testMatch: /.*\.mock\.spec\.ts$/,
      use: { browserName: "chromium" },
    },
    {
      // Against a live console: CONSOLE_LIVE_URL, default localhost:8080 (vite
      // dev or a real server). The nightly runs it against the Apache test server.
      name: "live",
      // An allow-list of the specs that pass against a server; add a new live
      // spec here once it does.
      testMatch: /(check-graphs|check-statistics|check-caches|check-histograms-config|admin-console|optimizer-volume)\.spec\.ts$/,
      use: { browserName: "chromium", baseURL: LIVE_ORIGIN },
    },
  ],
});

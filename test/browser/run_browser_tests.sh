#!/bin/bash
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2024-2026 We-Amp B.V.

#
# Runs the browser-based client-JS integration tests in headless Chromium.
# Installs playwright + a chromium binary on first run (cached afterwards:
# node_modules/ here, browsers under ~/.cache/ms-playwright).
#
# Requirements: node >= 18 with npm/npx on PATH.

set -e
cd "$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"

if [ ! -d node_modules/playwright ]; then
  npm ci --no-fund --no-audit
fi

# Fetch the chromium binary if this machine doesn't have it yet. Skip
# playwright's browser GC so this never deletes cached browsers that
# other projects on a shared machine still use. WebKit and Firefox are
# fetched only on request: the deferred-stylesheet loader test and the CSP
# nonce test also run in them then.
PLAYWRIGHT_SKIP_BROWSER_GC=1 npx playwright install chromium
if [ "${PAGESPEED_BROWSER_TESTS_WEBKIT:-0}" = "1" ]; then
  PLAYWRIGHT_SKIP_BROWSER_GC=1 npx playwright install webkit
fi
if [ "${PAGESPEED_BROWSER_TESTS_FIREFOX:-0}" = "1" ]; then
  PLAYWRIGHT_SKIP_BROWSER_GC=1 npx playwright install firefox
fi

node critical_css_beacon_test.mjs
node critical_css_loader_test.mjs
node add_instrumentation_test.mjs
node critical_images_beacon_test.mjs
node critical_images_beacon_modes_test.mjs
node csp_nonce_test.mjs
node lazyload_images_test.mjs
node missing_support_script_test.mjs
node responsive_js_test.mjs
node delay_images_test.mjs
node dedup_inlined_images_test.mjs
node js_defer_test.mjs
node js_defer_exports_test.mjs
node client_domain_rewriter_test.mjs
node defer_iframe_test.mjs
node deterministic_test.mjs
node extended_instrumentation_test.mjs

# Next and Nuxt need several hundred MB of packages: the plain run covers them
# only where the fixtures are already built (see hydration/run_module_check.sh).
hydration/build_all.sh --light
node hydration_test.mjs

// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.

// Browser tests for the scripts that filters add to a page whose
// Content-Security-Policy allows inline scripts by nonce: the critical images
// beacon, the instrumentation and the speculation rules. The markup is what
// the filters write (csp_nonce_test.cc checks that side), with the shipped
// scripts, and the pages come from a local server with real policy headers.
//
// The checks:
//   1. With the nonce the scripts run, both beacons arrive and the browser
//      reports no violation: header and <meta> policy, 'strict-dynamic',
//      hashes and 'unsafe-inline' next to the nonce, several policies.
//   2. What the filters rely on when they leave a script out: without the
//      nonce it is blocked, two policies with different nonces block it, and
//      connect-src blocks the beacons.
//   3. An event handler attribute is blocked under a nonce, so the images
//      beacon has to work without one.
//   4. The page's policy still blocks a script without the nonce, and a tag
//      the page left unfinished does not get to run with ours.
//
// Runs in Chromium, also in WebKit when PAGESPEED_BROWSER_TESTS_WEBKIT=1 and
// in Firefox when PAGESPEED_BROWSER_TESTS_FIREFOX=1.

import { chromium, firefox, webkit } from 'playwright';
import { createServer } from 'node:http';
import { dirname, join } from 'node:path';
import { fileURLToPath } from 'node:url';
import { loadCompiledAsset } from './lib.mjs';

const generated = join(dirname(fileURLToPath(import.meta.url)), '..', '..',
                       'net', 'instaweb', 'rewriter', 'generated');
const imagesJs =
    loadCompiledAsset(join(generated, 'critical_images_beacon_opt.cc'));
const instrumentationJs =
    loadCompiledAsset(join(generated, 'add_instrumentation_opt.cc'));

const GIF = Buffer.from(
    'R0lGODlhAQABAIAAAP///wAAACH5BAEAAAAALAAAAAABAAEAAAICRAEAOw==',
    'base64');
const NONCE = 'aB3+/-_9x==';
const BY_NONCE = `script-src 'nonce-${NONCE}'`;

// --- Local server ----------------------------------------------------------
let current = { policies: [], html: '' };
let requests = [];
const server = createServer((req, res) => {
  const { pathname } = new URL(req.url, 'http://localhost');
  let body = '';
  req.on('data', (chunk) => { body += chunk; });
  req.on('end', () => {
    requests.push({ pathname, body });
    if (pathname === '/') {
      res.writeHead(200, [
        ['Content-Type', 'text/html'],
        ...current.policies.map((p) => ['Content-Security-Policy', p]),
      ].flat());
      res.end(current.html);
    } else if (pathname === '/a.gif') {
      res.writeHead(200, { 'Content-Type': 'image/gif' });
      res.end(GIF);
    } else if (pathname === '/injected.js') {
      res.writeHead(200, { 'Content-Type': 'text/javascript' });
      res.end('window.injectedRan = true;');
    } else {
      res.writeHead(200, { 'Content-Type': 'text/html' });
      res.end('<!DOCTYPE html><title>next</title>');
    }
  });
});
await new Promise((resolve) => server.listen(0, '127.0.0.1', resolve));
const origin = `http://127.0.0.1:${server.address().port}`;

// --- Pages -----------------------------------------------------------------
// As written by the filters; nonce null leaves the attribute out.
function page({ nonce = NONCE, head = '', body = '', imgExtra = '' } = {}) {
  const n = nonce === null ? '' : ` nonce="${nonce}"`;
  return `<!DOCTYPE html><html><head>${head}<title>t</title>` +
    `<script${n}>window.mod_pagespeed_start = Number(new Date());<\/script>` +
    `</head><body>` +
    `<img src="/a.gif" width="50" height="50" data-pagespeed-url-hash="42"` +
    `${imgExtra}>${body}` +
    `<script${n} data-pagespeed-no-defer>${imagesJs}\n` +
    `pagespeed.CriticalImages.Run('/images','${origin}/','oh',true,false,` +
    `'id');<\/script>` +
    `<script${n} data-pagespeed-no-defer>${instrumentationJs}\n` +
    `pagespeed.addInstrumentationInit('/instrumentation', '', '${origin}/');` +
    `<\/script>` +
    `<script${n} type="speculationrules">{"prefetch":[{"source":"document",` +
    `"where":{"href_matches":"/never/*"}}]}<\/script></body></html>`;
}

let failures = 0;
function check(ok, label) {
  console.log(`${ok ? 'ok  ' : 'FAIL'} ${label}`);
  if (!ok) failures++;
}

const got = (pathname) => requests.filter((r) => r.pathname === pathname);

async function waitFor(cond, ms) {
  const end = Date.now() + ms;
  while (!cond() && Date.now() < end) {
    await new Promise((r) => setTimeout(r, 25));
  }
}

// Loads the page, waits for the images beacon if one is expected, then leaves
// the page, which makes the instrumentation report.
async function visit(browser, policies, html, expectBeacons) {
  current = { policies, html };
  requests = [];
  const context = await browser.newContext();
  const tab = await context.newPage();
  await tab.addInitScript(() => {
    window.violations = [];
    document.addEventListener('securitypolicyviolation', (e) => {
      window.violations.push(`${e.effectiveDirective} ${e.blockedURI}`);
    });
  });
  await tab.goto(`${origin}/`, { waitUntil: 'load' });
  await waitFor(() => got('/images').length > 0, expectBeacons ? 5000 : 400);
  const state = await tab.evaluate(() => ({
    violations: window.violations,
    started: typeof window.mod_pagespeed_start === 'number',
    injectedRan: window.injectedRan === true,
    handlerRan: window.handlerRan === true,
  }));
  await tab.goto(`${origin}/next`);
  await waitFor(() => got('/instrumentation').length > 0,
                expectBeacons ? 5000 : 400);
  await context.close();
  return {
    ...state,
    images: got('/images'),
    instrumentation: got('/instrumentation'),
  };
}

async function run(engine) {
  const browser = await engine.launch();
  const name = `${engine.name()} ${browser.version()}`;

  // --- 1. The scripts run with the nonce -----------------------------------
  const meta = `<meta http-equiv="Content-Security-Policy" ` +
               `content="${BY_NONCE}">`;
  for (const [label, policies, head] of [
    ['header', [BY_NONCE], ''],
    ['<meta>', [], meta],
    ['header and <meta>', [BY_NONCE], meta],
    ['strict-dynamic', [`${BY_NONCE} 'strict-dynamic' https: 'unsafe-inline'`],
     ''],
    ['a hash next to it',
     [`${BY_NONCE} 'sha256-47DEQpj8HBSa+/TImW+5JCeuQeRkm5NMpJWZG3hSuFU='`], ''],
    ['script-src-elem', [`script-src 'none'; script-src-elem 'nonce-${NONCE}'`],
     ''],
    ['default-src', [`default-src 'self' 'nonce-${NONCE}'`], ''],
    ['two policies', [`${BY_NONCE} 'nonce-other'`, "script-src 'unsafe-inline'"],
     ''],
    ['connect-src',
     [`default-src 'none'; img-src 'self'; connect-src 'self'; ${BY_NONCE}`],
     ''],
  ]) {
    const r = await visit(browser, policies, page({ head }), true);
    check(r.violations.length === 0,
          `${name}, ${label}: no violation ${JSON.stringify(r.violations)}`);
    check(r.started, `${name}, ${label}: head script ran`);
    check(r.images.length === 1 && r.images[0].body.includes('ci=42'),
          `${name}, ${label}: images beacon names the image`);
    check(r.instrumentation.length === 1,
          `${name}, ${label}: instrumentation beacon`);
  }

  // --- 2. Where the filters leave the scripts out --------------------------
  for (const [label, policies, nonce] of [
    ['no nonce on the scripts', [BY_NONCE], null],
    ['nonce in another case', [BY_NONCE], NONCE.toLowerCase()],
    ['policies with different nonces', [BY_NONCE, "script-src 'nonce-other'"],
     NONCE],
  ]) {
    const r = await visit(browser, policies, page({ nonce }), false);
    check(!r.started && r.images.length === 0 && r.instrumentation.length === 0,
          `${name}, ${label}: blocked`);
    check(r.violations.length >= 3, `${name}, ${label}: violations reported`);
  }
  {
    const r = await visit(
        browser, [`default-src 'none'; img-src 'self'; ${BY_NONCE}`], page(),
        false);
    check(r.started && r.images.length === 0,
          `${name}, connect-src: images beacon blocked`);
    check(r.violations.some((v) => v.startsWith('connect-src')),
          `${name}, connect-src: violation reported`);
  }

  // --- 3. Event handler attributes -----------------------------------------
  {
    const r = await visit(
        browser, [`${BY_NONCE} 'unsafe-inline'`],
        page({ imgExtra: ` nonce="${NONCE}" onload="window.handlerRan=true"` }),
        true);
    check(!r.handlerRan, `${name}: event handler blocked`);
    check(r.images.length === 1, `${name}: images beacon sent without it`);
  }

  // --- 4. The policy still holds -------------------------------------------
  for (const policy of [BY_NONCE, `${BY_NONCE} 'strict-dynamic'`]) {
    const r = await visit(
        browser, [policy],
        page({ body: '<script src="/injected.js"><\/script>' +
                     '<script>window.injectedRan = true;<\/script>' }),
        true);
    check(!r.injectedRan && got('/injected.js').length === 0,
          `${name}, ${policy}: other scripts stay blocked`);
    check(r.images.length === 1, `${name}, ${policy}: ours run next to them`);
  }
  for (const unfinished of ['<script src=/injected.js ',
                            '<script src=/injected.js a=']) {
    const r = await visit(browser, [BY_NONCE], page({ body: unfinished }),
                          false);
    check(!r.injectedRan, `${name}: ${unfinished}: does not run`);
  }

  await browser.close();
}

const engines = [chromium];
if (process.env.PAGESPEED_BROWSER_TESTS_WEBKIT === '1') engines.push(webkit);
if (process.env.PAGESPEED_BROWSER_TESTS_FIREFOX === '1') engines.push(firefox);
for (const engine of engines) {
  await run(engine);
}
server.close();

if (failures > 0) {
  console.error(`${failures} check(s) failed`);
  process.exit(1);
}
console.log('all checks passed');

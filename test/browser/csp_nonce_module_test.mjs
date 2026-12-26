// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.

// Browser tests for pages whose Content-Security-Policy has a new nonce in
// each response, as nginx with the module serves them (csp_nonce_test.mjs
// covers the markup on its own). This file is the application behind nginx;
// csp_nonce/run_module_check.sh starts the servers and says which is which.
//
// To run it, from the top of the repository:
//
//   test/browser/csp_nonce/run_module_check.sh out/csp-nonce \
//     "$(tools/ci/ensure-dev-image.sh arm64 docker)"
//
// (amd64 on x86-64). out/csp-nonce holds the module, built in that image, and
// the optimizer's worker and library; see run_module_check.sh.
//
// In every browser, for every server and policy: the browser reports no
// violation, the page's own script and every script the module added ran with
// the nonce of that response, and both beacons arrive.

import { chromium, firefox, webkit } from 'playwright';
import { randomBytes } from 'node:crypto';
import { existsSync, readFileSync } from 'node:fs';
import { createServer } from 'node:http';

const SERVERS = [
  { port: 8080, name: 'core' },
  { port: 8081, name: 'stored pages', stores: true },
  { port: 8082, name: 'more filters', more: true },
];
const POLICIES = {
  header: (n) => `script-src 'nonce-${n}'`,
  meta: (n) => `script-src 'nonce-${n}'`,
  strict: (n) => `script-src 'nonce-${n}' 'strict-dynamic' https: ` +
                 `'unsafe-inline'; object-src 'none'; base-uri 'none'`,
  closed: (n) => `default-src 'none'; img-src 'self'; connect-src 'self'; ` +
                 `script-src 'nonce-${n}'`,
};
// What the module adds with the core filters: two scripts of
// add_instrumentation, one of insert_speculation_rules, the images beacon.
const ADDED = [
  'window.mod_pagespeed_start = Number(',
  'pagespeed.addInstrumentationInit(',
  '"prefetch"',
  'pagespeed.CriticalImages.Run(',
];

// Requests to the site itself are not allowed: the two scripts that would send
// beacons stay out.
const NO_BEACONS = (n) => `default-src 'none'; img-src 'self'; ` +
                          `script-src 'nonce-${n}'`;

const GIF = Buffer.from(
    'R0lGODlhAQABAIAAAP///wAAACH5BAEAAAAALAAAAAABAAEAAAICRAEAOw==',
    'base64');

// --- The application -------------------------------------------------------
const hits = {};
const app = createServer((req, res) => {
  const { pathname } = new URL(req.url, 'http://localhost');
  hits[pathname] = (hits[pathname] ?? 0) + 1;
  if (pathname === '/a.gif') {
    res.writeHead(200, { 'Content-Type': 'image/gif',
                         'Cache-Control': 'max-age=600' });
    res.end(GIF);
    return;
  }
  const kind = pathname.split('/')[1];
  const nonce = randomBytes(18).toString('base64');
  const policy = (kind === 'nobeacons' ? NO_BEACONS : POLICIES[kind])?.(nonce);
  const headers = { 'Content-Type': 'text/html',
                    'Cache-Control': 'max-age=600' };
  if (policy && kind !== 'meta') headers['Content-Security-Policy'] = policy;
  const attr = policy ? ` nonce="${nonce}"` : '';
  const meta = kind === 'meta' ?
      `<meta http-equiv="Content-Security-Policy" content="${policy}">` : '';
  res.writeHead(200, headers);
  res.end(`<!DOCTYPE html><html><head>${meta}<title>t</title></head><body>` +
          `<script${attr}>window.ownScript = true;<\/script>` +
          `<img src="/a.gif" width="50" height="50">` +
          `<a href="/next">next</a></body></html>`);
});
await new Promise((resolve) => app.listen(8100, '127.0.0.1', resolve));

let failures = 0;
let passes = 0;
function check(ok, label, detail = '') {
  if (ok) {
    passes++;
  } else {
    failures++;
  }
  console.log(`${ok ? 'ok  ' : 'FAIL'} ${label}${ok ? '' : ` ${detail}`}`);
}

// The module takes a browser that says it is headless for a bot, and bots get
// no beacons.
async function launch(engine) {
  const browser = await engine.launch();
  const tab = await browser.newPage();
  const agent = await tab.evaluate(() => navigator.userAgent);
  await tab.close();
  browser.visitor = agent.replace('Headless', '');
  return browser;
}

async function waitFor(cond, ms) {
  const end = Date.now() + ms;
  while (Date.now() < end) {
    if (await cond()) return true;
    await new Promise((r) => setTimeout(r, 50));
  }
  return cond();
}

// The beacons nginx answered for a page. The images beacon's report starts with
// the hash of the options, the instrumentation's with the load time.
const IMAGES = 'oh=';
const INSTRUMENTATION = 'ets=load';
function beacons(port, report, path) {
  return readFileSync(process.env.ACCESS_LOG, 'utf8').split('\n').filter(
      (line) => {
        const [p, m, status, uri, body] = line.split(' ');
        return p === String(port) && m === 'POST' && status === '204' &&
            uri.startsWith('/ngx_pagespeed_beacon') &&
            decodeURIComponent(uri).endsWith(path) &&
            decodeURIComponent(body).includes(report);
      }).length;
}

// Loads the page, waits for its images beacon, then leaves it, which makes
// the instrumentation report.
async function visit(browser, server, path) {
  const context = await browser.newContext({ userAgent: browser.visitor });
  const tab = await context.newPage();
  const reported = [];
  tab.on('console', (m) => {
    // Firefox also notes which fallback values of a policy it ignores.
    if (/content.security.policy/i.test(m.text()) &&
        !/Content-Security-Policy: Ignoring /.test(m.text())) {
      reported.push(m.text());
    }
  });
  tab.on('pageerror', (e) => reported.push(String(e)));
  await tab.addInitScript(() => {
    window.violations = [];
    document.addEventListener('securitypolicyviolation', (e) => {
      window.violations.push(
          `${e.effectiveDirective} ${e.blockedURI} ${e.sample}`);
    });
  });
  const before = {
    images: beacons(server.port, IMAGES, path),
    instrumentation: beacons(server.port, INSTRUMENTATION, path),
  };
  const response = await tab.goto(`http://localhost:${server.port}${path}`,
                                  { waitUntil: 'load' });
  const images = await waitFor(
      () => beacons(server.port, IMAGES, path) > before.images, 5000);
  const state = await tab.evaluate(() => ({
    violations: window.violations,
    ownScript: window.ownScript === true,
    started: typeof window.mod_pagespeed_start === 'number',
    scripts: [...document.scripts].map(
        (s) => ({ nonce: s.nonce, text: s.textContent })),
  }));
  const html = await response.text();
  const policy = response.headers()['content-security-policy'] ?? html;
  await tab.goto(`http://localhost:${server.port}/next`);
  const instrumentation = await waitFor(
      () => beacons(server.port, INSTRUMENTATION, path) > before.instrumentation,
      5000);
  await context.close();
  return { ...state, images, instrumentation,
           reported: [...reported, ...state.violations],
           nonce: /'nonce-([^']+)'/.exec(policy)?.[1] };
}

async function run(engine) {
  const browser = await launch(engine);
  const name = `${engine.name()} ${browser.version()}`;
  for (const server of SERVERS) {
    for (const kind of Object.keys(POLICIES)) {
      const label = `${name}, ${server.name}, ${kind}`;
      const path = `/${kind}/${engine.name()}-${server.port}`;
      const r = await visit(browser, server, path);
      check(r.reported.length === 0, `${label}: no violation`,
            JSON.stringify(r.reported));
      check(r.ownScript && r.started, `${label}: the scripts ran`);
      for (const code of ADDED) {
        const found = r.scripts.filter((s) => s.text.includes(code));
        check(found.length === 1, `${label}: one script with ${code}`,
              `${found.length}`);
      }
      check(r.nonce && r.scripts.every((s) => s.nonce === r.nonce),
            `${label}: every script has the response's nonce`,
            JSON.stringify([r.nonce, r.scripts]));
      if (!server.more) {
        check(r.scripts.length === ADDED.length + 1,
              `${label}: no other script`, `${r.scripts.length}`);
      }
      check(r.images, `${label}: images beacon`);
      check(r.instrumentation, `${label}: instrumentation beacon`);
      // The same page again, as another visitor.
      const again = await visit(browser, server, path);
      check(again.reported.length === 0 && again.ownScript && again.started,
            `${label}: second visitor, the scripts ran without a violation`,
            JSON.stringify(again.reported));
      check(again.nonce && again.nonce !== r.nonce,
            `${label}: second visitor, new nonce`);
    }
    const label = `${name}, ${server.name}, no beacons allowed`;
    const r = await visit(browser, server,
                          `/nobeacons/${engine.name()}-${server.port}`);
    check(r.reported.length === 0, `${label}: no violation`,
          JSON.stringify(r.reported));
    check(r.ownScript && !r.images && !r.instrumentation &&
              !r.scripts.some((s) => s.text.includes(ADDED[1]) ||
                                     s.text.includes(ADDED[3])),
          `${label}: beacon scripts left out, no beacon sent`,
          JSON.stringify(r.scripts));
  }
  await browser.close();
}

// The servers are up, and the one that stores pages does: a page without a
// policy is answered without asking the application again.
async function status(port, path) {
  try {
    const r = await fetch(`http://localhost:${port}${path}`);
    await r.text();
    return r.status;
  } catch {
    return 0;
  }
}
for (const { port } of SERVERS) {
  if (!await waitFor(async () => existsSync(process.env.ACCESS_LOG) &&
                         await status(port, '/plain/up') === 200, 60000)) {
    throw new Error(`no answer on port ${port}`);
  }
}

{
  const browser = await chromium.launch();
  for (const { port, name, stores } of SERVERS) {
    const path = `/plain/stored-${port}`;
    const reused = await waitFor(async () => {
      const context = await browser.newContext();
      const tab = await context.newPage();
      const before = hits[path] ?? 0;
      await tab.goto(`http://localhost:${port}${path}`);
      await context.close();
      return before > 0 && hits[path] === before;
    }, stores ? 30000 : 3000);
    check(reused === (stores === true),
          `${name}: a page without a policy is ${stores ? '' : 'not '}reused`);
  }
  await browser.close();
}

for (const engine of [chromium, firefox, webkit]) await run(engine);
app.close();

console.log(`${passes} passed, ${failures} failed`);
process.exit(failures > 0 ? 1 : 0);

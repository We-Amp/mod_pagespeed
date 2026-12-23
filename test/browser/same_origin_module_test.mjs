// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.

// Browser tests for files that two origins of one site share, as nginx or
// Apache with the module and the optimizer serves them over HTTPS. This file
// is the application behind the server; same_origin/run_module_check.sh starts
// the server and says how to run it.
//
// The application sends Access-Control-Allow-Origin and Vary: Origin only to a
// request that has an Origin header, so the optimizer's copy has neither. A
// browser keeps one HTTP cache for all origins of a site. www.example.test
// loads its own files first; the copies the browser then holds must not be
// used for shop.example.test, where they would be blocked.
//
// The control is the same server through a proxy (port 8443) that takes Origin
// out of Vary. There the files must be blocked in Chromium, or the test proves
// nothing.

import { chromium, firefox, webkit } from 'playwright';
import { createHash, X509Certificate } from 'node:crypto';
import { globSync, readFileSync } from 'node:fs';
import { createServer } from 'node:http';
import http2 from 'node:http2';
import https from 'node:https';

const WWW = 'www.example.test';
const SHOP = 'shop.example.test';
const DIRECT = '';
const CONTROL = ':8443';
const key = readFileSync('/tls/key.pem');
const cert = readFileSync('/tls/cert.pem');

// The one font that comes with the packages.
const [FONT] = globSync('node_modules/playwright-core/lib/vite/**/codicon*.ttf');

const FILES = {
  '/m.js': ['text/javascript', `
      // Says that the module ran, for the page to see.
      const   loaded   =   true;
      window.moduleRan   =   loaded;
      `],
  '/c.css': ['text/css', `
      /* The colour the page checks. */
      #target   {   color :  rgb( 0 , 128 , 0 ) ;   }
      `],
  '/f.ttf': ['font/ttf', readFileSync(FONT)],
};
const NAMES = Object.keys(FILES);

const app = createServer((req, res) => {
  const { pathname } = new URL(req.url, 'http://localhost');
  if (pathname === '/page.html') {
    const own = `https://${WWW}${req.headers.host.replace(/^[^:]*/, '')}`;
    res.writeHead(200, { 'Content-Type': 'text/html', 'Cache-Control': 'no-store' });
    res.end(`<!DOCTYPE html><html><head><title>t</title>
        <style>@font-face { font-family: F; src: url(${own}/f.ttf); }</style>
        <link rel="stylesheet" crossorigin href="${own}/c.css">
        <script type="module" src="${own}/m.js"></script></head>
        <body><p id="target">text</p></body></html>`);
    return;
  }
  const file = FILES[pathname];
  if (!file) {
    res.writeHead(404);
    res.end();
    return;
  }
  const headers = { 'Content-Type': file[0], 'Cache-Control': 'public, max-age=600' };
  if (req.headers.origin) {
    headers['Access-Control-Allow-Origin'] = req.headers.origin;
    headers.Vary = 'Origin';
  }
  res.writeHead(200, headers);
  res.end(file[1]);
});
await new Promise((resolve) => app.listen(8100, '127.0.0.1', resolve));

function tokens(vary) {
  return (vary ?? '').toLowerCase().split(',').map((t) => t.trim()).filter(Boolean);
}

const control = https.createServer({ key, cert }, (req, res) => {
  const forward = https.request({
    host: '127.0.0.1', port: 443, servername: WWW, rejectUnauthorized: false,
    method: req.method, path: req.url, headers: req.headers,
  }, (answer) => {
    const headers = { ...answer.headers };
    const vary = tokens(headers.vary).filter((t) => t !== 'origin');
    delete headers.vary;
    if (vary.length > 0) headers.vary = vary.join(', ');
    res.writeHead(answer.statusCode, headers);
    answer.pipe(res);
  });
  forward.on('error', () => res.destroy());
  req.pipe(forward);
});
await new Promise((resolve) => control.listen(8443, '127.0.0.1', resolve));

let failures = 0;
function check(ok, label, detail = '') {
  if (!ok) failures++;
  console.log(`${ok ? 'ok  ' : 'FAIL'} ${label}${ok ? '' : ` ${detail}`}`);
}
const sleep = (ms) => new Promise((resolve) => setTimeout(resolve, ms));

// The answer's headers, with its length.
function get(port, path) {
  return new Promise((resolve, reject) => {
    https.get({
      host: '127.0.0.1', port: port === DIRECT ? 443 : 8443, servername: WWW,
      rejectUnauthorized: false, path, headers: { Host: `${WWW}${port}` },
    }, (res) => {
      let length = 0;
      res.on('data', (chunk) => { length += chunk.length; });
      res.on('end', () => resolve({ ...res.headers, length }));
    }).on('error', reject);
  });
}

// --- The optimizer has its copies -----------------------------------------
for (const port of [DIRECT, CONTROL]) {
  for (const path of NAMES) {
    let answer = {};
    let ready = false;
    for (let i = 0; i < 240 && !ready; i++) {
      answer = await get(port, path).catch((e) => ({ error: e.message }));
      // A font is not made smaller.
      ready = answer.age !== undefined &&
          (path === '/f.ttf' || answer.length < FILES[path][1].length);
      if (!ready) await sleep(500);
    }
    check(ready, `${WWW}${port}${path} comes from the optimizer's cache`,
          JSON.stringify(answer));
  }
}

// --- Repeated header lines over HTTP/2 ------------------------------------
const session = http2.connect(`https://${WWW}`, { rejectUnauthorized: false });
function get2(headers) {
  return new Promise((resolve, reject) => {
    const stream = session.request({ ':path': '/m.js', ...headers });
    let answer;
    stream.on('response', (h) => { answer = h; });
    stream.on('data', () => {});
    stream.on('end', () => resolve({ ...answer }));
    stream.on('error', reject);
    stream.end();
  });
}
const OWN = `https://${WWW}`;
const once = await get2({ origin: OWN, 'sec-fetch-site': 'same-origin' });
check(once.age !== undefined && tokens(once.vary).includes('origin'),
      'HTTP/2: the page\'s own origin gets the copy', JSON.stringify(once));
for (const [label, headers] of Object.entries({
  'Sec-Fetch-Site twice, the same':
      { origin: OWN, 'sec-fetch-site': ['same-origin', 'same-origin'] },
  'Sec-Fetch-Site twice, different':
      { origin: OWN, 'sec-fetch-site': ['same-origin', 'cross-site'] },
  'Origin twice, the same':
      { origin: [OWN, OWN], 'sec-fetch-site': 'same-origin' },
  'Origin twice, different':
      { origin: [OWN, `https://${SHOP}`], 'sec-fetch-site': 'same-origin' },
})) {
  const answer = await get2(headers);
  check(answer[':status'] === 200 && answer.age === undefined,
        `HTTP/2: ${label}: the application answers`, JSON.stringify(answer));
}
session.close();

// --- The browsers ---------------------------------------------------------
async function visit(context, host, port) {
  const page = await context.newPage();
  const files = {};
  page.on('response', async (response) => {
    const path = new URL(response.url()).pathname;
    if (!NAMES.includes(path)) return;
    files[path] = { ...await response.allHeaders().catch(() => ({})),
                    sent: await response.request().allHeaders().catch(() => ({})) };
  });
  await page.goto(`https://${host}${port}/page.html`, { waitUntil: 'load' });
  const blocked = await page.evaluate(async () => {
    const font = await document.fonts.load('16px F').then((f) => f.length === 1, () => false);
    const color = getComputedStyle(document.getElementById('target')).color;
    return [['/m.js', window.moduleRan === true], ['/c.css', color === 'rgb(0, 128, 0)'],
            ['/f.ttf', font]].filter(([, ok]) => !ok).map(([name]) => name);
  });
  await sleep(200);
  await page.close();
  return { blocked, files };
}

// Chromium keeps nothing from a server whose certificate it was only told to
// put up with, so it is told to trust this key.
const spki = createHash('sha256').update(
    new X509Certificate(cert).publicKey.export({ type: 'spki', format: 'der' })).digest('base64');
const BROWSERS = {
  chromium: () => chromium.launch({
    channel: 'chromium', args: [`--ignore-certificate-errors-spki-list=${spki}`] }),
  firefox: () => firefox.launch(),
  webkit: () => webkit.launch(),
};
for (const [name, launch] of Object.entries(BROWSERS)) {
  const browser = await launch();
  const label = `${name} ${browser.version()}`;
  for (const port of [DIRECT, CONTROL]) {
    const context = await browser.newContext({ ignoreHTTPSErrors: name !== 'chromium' });
    const www = await visit(context, WWW, port);
    const shop = await visit(context, SHOP, port);
    const again = await visit(context, WWW, port);
    await context.close();
    const seen = NAMES.map((path) => {
      const f = www.files[path] ?? { sent: {} };
      return `${path} origin=${f.sent.origin ?? '-'} site=${f.sent['sec-fetch-site'] ?? '-'} ` +
          `age=${f.age ?? '-'} vary=${f.vary ?? '-'}`;
    }).join('; ');
    const where = `${label}, ${port === DIRECT ? 'direct' : 'control'}`;
    console.log(`     ${where}: ${seen}`);
    console.log(`     ${where}: blocked on www [${www.blocked}], then shop [${shop.blocked}], ` +
                `then www [${again.blocked}]`);
    if (name !== 'chromium') {
      // Here these two fetch the files again for shop, also in the control, so
      // they say nothing about the cache.
      check([www, shop, again].every((v) => v.blocked.length === 0),
            `${where}: www and shop load the files`);
      continue;
    }
    check(NAMES.every((path) => www.files[path]?.sent.origin && www.files[path].age !== undefined),
          `${where}: www sends Origin and gets the copies`, seen);
    check(www.blocked.length === 0 && again.blocked.length === 0,
          `${where}: www loads its files, before and after shop`);
    if (port === DIRECT) {
      check(shop.blocked.length === 0, `${where}: shop loads them too`, `${shop.blocked}`);
    } else {
      check(shop.blocked.length === NAMES.length,
            `${where}: shop is blocked, so the browser used its own copies`, `${shop.blocked}`);
    }
  }
  await browser.close();
}
console.log(failures ? `same_origin_module_test: ${failures} failed`
                     : 'same_origin_module_test: all passed');
process.exit(failures ? 1 : 0);

// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.

// Real-browser check that a page with integrity hashes on its own files works
// through a server running the module: every file applies or runs, in
// Chromium, Firefox and WebKit, whatever the files' lifetime and whether the
// files or the page were requested first. After every view the files' own URLs
// must also answer with the origin's bytes.
//
// A row counts only when the server is shown to optimize the files of its
// directory. Where the files come first, each of them must have been replaced
// by an optimized copy before the page is seen. In the later views, a file of
// the same directory that no HTML names with a hash must be.
//
// Needs INTEGRITY_ORIGIN=http://host, a server with the pages of
// integrity/build_fixtures.mjs (INTEGRITY_FIXTURES); see
// integrity/run_module_check.sh. INTEGRITY_AFTER_RESTART=1 is the second run,
// after a restart of the server: it repeats only the later views.
//
// Files that only a script names cannot be known from the HTML. They are
// reported, and do not fail the run.

import fs from 'node:fs';
import path from 'node:path';
import * as playwright from 'playwright';
import {
  BROWSERS, CSS, FILES, JS, LIFETIMES, MODULES, ORDERS, SCRIPTED, caseDir, controlDir,
} from './integrity/build_fixtures.mjs';

const ORIGIN = process.env.INTEGRITY_ORIGIN;
const FIXTURES = process.env.INTEGRITY_FIXTURES;
const AFTER_RESTART = process.env.INTEGRITY_AFTER_RESTART === '1';
if (!ORIGIN || !FIXTURES) {
  console.error('integrity_test: set INTEGRITY_ORIGIN and INTEGRITY_FIXTURES');
  process.exit(2);
}

const failures = [];
const sleep = (ms) => new Promise((resolve) => setTimeout(resolve, ms));

async function sameAsSource(dir, file) {
  // One request a connection: a server may close a kept one at any time.
  const response = await fetch(`${ORIGIN}/${dir}/${file}`, { headers: { connection: 'close' } });
  const served = Buffer.from(await response.arrayBuffer());
  return response.status === 200 && served.equals(fs.readFileSync(path.join(FIXTURES, dir, file)));
}

// Requests `files` of `dirs` until the server answers each with an optimized
// copy, for at most 60 s. Returns those it did not optimize.
async function optimizeFiles(dirs, files = FILES) {
  let left = dirs.flatMap((dir) => files.map((file) => [dir, file]));
  for (const end = Date.now() + 60000; left.length > 0 && Date.now() < end; await sleep(500)) {
    const same = await Promise.all(left.map(([dir, file]) => sameAsSource(dir, file)));
    left = left.filter((_, i) => same[i]);
  }
  return left.map((names) => names.join('/'));
}

// The parts of the page that did not work, and what the browser said.
async function visit(browser, dir) {
  const context = await browser.newContext();
  const page = await context.newPage();
  const messages = [];
  page.on('console', (m) => messages.push(m.text()));
  page.on('pageerror', (e) => messages.push(e.message));
  await page.goto(`${ORIGIN}/${dir}/page.html`, { waitUntil: 'load' });
  const state = () => page.evaluate(([css, scripts]) => {
    const green = (id) => getComputedStyle(document.getElementById(id)).color === 'rgb(0, 128, 0)';
    return [...css.filter((n) => !green(n)), ...scripts.filter((n) => !window.ran?.[n])];
  }, [CSS, [...JS, ...MODULES, ...SCRIPTED]]);
  let broken = await state();
  for (let i = 0; broken.length > 0 && i < 20; i++) {
    await sleep(100);
    broken = await state();
  }
  await context.close();
  return { broken, messages };
}

// Files without integrity are still optimized; without this the rest would
// prove nothing.
const left = await optimizeFiles(LIFETIMES.map(controlDir));
if (left.length > 0) failures.push(`not optimized without integrity: ${left.join(' ')}`);
const notProven = new Set();
if (!AFTER_RESTART) {
  const dirs = LIFETIMES.flatMap((l) => BROWSERS.map((b) => caseDir(l, b, 'files')));
  for (const file of await optimizeFiles(dirs)) notProven.add(file);
}

for (const name of BROWSERS) {
  const browser = await playwright[name].launch();
  for (const lifetime of LIFETIMES) {
    const control = await visit(browser, controlDir(lifetime));
    if (control.broken.length > 0) {
      failures.push(`${name} ${controlDir(lifetime)}: ${control.broken.join(' ')}`);
    }
    for (const order of ORDERS) {
      const dir = caseDir(lifetime, name, order);
      for (const view of AFTER_RESTART ? ['after restart'] : ['first', 'second', 'later']) {
        let unproven = [];
        if (view === 'first' && order === 'files') {
          unproven = FILES.map((file) => `${dir}/${file}`).filter((file) => notProven.has(file));
        } else if (view === 'later' || AFTER_RESTART) {
          // Give the server the time in which it would optimize the files.
          for (let i = 0; i < 10; i++) {
            await Promise.all(FILES.map((file) => sameAsSource(dir, file)));
            await sleep(500);
          }
          unproven = await optimizeFiles([dir], [`${SCRIPTED[0]}.js`]);
        }
        const { broken, messages } = await visit(browser, dir);
        const named = FILES.filter((file) => !SCRIPTED.includes(path.parse(file).name));
        const same = await Promise.all(named.map((file) => sameAsSource(dir, file)));
        const changed = named.filter((_, i) => !same[i]);
        const known = broken.filter((n) => SCRIPTED.includes(n));
        const bad = [
          ...broken.filter((n) => !SCRIPTED.includes(n)),
          ...changed.map((file) => `${file} (changed bytes)`),
          ...unproven.map((file) => `${file} (never optimized: proves nothing)`),
        ];
        const line = `${name} ${browser.version()} ${lifetime}, ${order} first, ${view} view`;
        console.log(`${bad.length > 0 ? 'FAIL' : 'ok  '} ${line}` +
          (bad.length > 0 ? `: ${bad.join(' ')}` : '') +
          (known.length > 0 ? ` (named by script only, blocked: ${known.join(' ')})` : ''));
        if (bad.length > 0) {
          failures.push(`${line}: ${bad.join(' ')}`);
          for (const m of new Set(messages)) console.log(`       ${m.slice(0, 200)}`);
        }
      }
    }
  }
  await browser.close();
}

if (failures.length > 0) {
  console.error(`integrity_test: ${failures.length} failure(s)\n  ${failures.join('\n  ')}`);
  process.exit(1);
}
console.log('integrity_test: all passed');

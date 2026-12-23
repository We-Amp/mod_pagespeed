// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.

// Writes the pages of ../integrity_test.mjs: build_fixtures.mjs <out dir>.
//
// Every page names files of its own with an integrity hash in each way HTML
// can: classic scripts and stylesheets with and without a preload, a module, a
// modulepreload and an import map. The files have comments and spaces, so the
// server has something to minify. Each case has its own directory, because
// what the server learned from one page view changes the next one.

import { createHash } from 'node:crypto';
import fs from 'node:fs';
import path from 'node:path';

export const BROWSERS = ['chromium', 'firefox', 'webkit'];
// The directory's first word selects the Cache-Control header of its files
// (start-server.sh).
export const LIFETIMES = ['none', 'month', 'year'];
// files: the files are fetched and optimized before anyone sees the page.
// page: the page is the first request.
export const ORDERS = ['files', 'page'];
// The control pages name the same files without integrity.
export const caseDir = (lifetime, browser, order) => `${lifetime}-${browser}-${order}`;
export const controlDir = (lifetime) => `${lifetime}-control`;

export const CSS = ['css', 'css_pre'];
export const JS = ['js', 'js_pre'];
export const MODULES = ['mod', 'mod_pre', 'mod_map'];
// Named only by a script: no HTML tells the server about these.
export const SCRIPTED = ['scripted', 'fetched'];
export const FILES = [
  ...CSS.map((n) => `${n}.css`),
  ...[...JS, ...MODULES, ...SCRIPTED].map((n) => `${n}.js`),
];

const sri = (text) => `sha384-${createHash('sha384').update(text).digest('base64')}`;
const repeat = (f) => Array.from({ length: 30 }, (_, i) => f(i)).join('');

function cssFile(name) {
  const pad = repeat((i) => `/* a comment ${i} */\n.unused-${i}   {\n    margin :  0px   0px ;\n}\n\n`);
  // The relative url() shows whether a copy under another URL kept its bytes.
  return `/* ${name} */\n${pad}.bg  {  background : url( "img/none.png" ) ;  }\n` +
    `#${name}   {\n    color :  rgb( 0 , 128 , 0 ) ;\n}\n`;
}

function jsFile(name) {
  const pad = repeat((i) => `// a comment ${i}\nfunction   unused_${name}_${i} ( a ,  b )   {\n    return   a   +   b ;\n}\n\n`);
  const exported = MODULES.includes(name) ? 'export  const  value  =  1 ;\n' : '';
  return `// ${name}\n${pad}${exported}window . ran   =   window . ran  ||  { } ;\nwindow . ran . ${name}  =  true ;\n`;
}

function build(out, dir, withIntegrity) {
  const root = path.join(out, dir);
  fs.mkdirSync(root, { recursive: true });
  const hash = {};
  for (const file of FILES) {
    const name = path.parse(file).name;
    const text = file.endsWith('.css') ? cssFile(name) : jsFile(name);
    fs.writeFileSync(path.join(root, file), text);
    hash[file] = sri(text);
  }
  const url = (file) => `/${dir}/${file}`;
  const attr = (file) => (withIntegrity ? ` integrity="${hash[file]}"` : '');
  const importMap = { imports: { mapped: url('mod_map.js') } };
  if (withIntegrity) importMap.integrity = { [url('mod_map.js')]: hash['mod_map.js'] };
  const options = withIntegrity ? `, { integrity: "${hash['fetched.js']}" }` : '';
  const scripted = withIntegrity ? `s.integrity = "${hash['scripted.js']}"; s.crossOrigin = "anonymous";` : '';
  fs.writeFileSync(path.join(root, 'page.html'), `<!DOCTYPE html>
<html><head><title>${dir}</title>
<script type="importmap">${JSON.stringify(importMap)}</script>
<link rel="preload" as="style" href="${url('css_pre.css')}"${attr('css_pre.css')}>
<link rel="preload" as="script" href="${url('js_pre.js')}"${attr('js_pre.js')}>
<link rel="modulepreload" href="${url('mod_pre.js')}"${attr('mod_pre.js')}>
<link rel="stylesheet" href="${url('css.css')}"${attr('css.css')}>
<link rel="stylesheet" href="${url('css_pre.css')}"${attr('css_pre.css')}>
</head><body>
<p id="css">css</p><p id="css_pre">css_pre</p>
<script src="${url('js.js')}"${attr('js.js')}></script>
<script src="${url('js_pre.js')}"${attr('js_pre.js')}></script>
<script type="module" src="${url('mod.js')}"${attr('mod.js')}></script>
<script type="module">import {value} from "${url('mod_pre.js')}";</script>
<script type="module">import {value} from "mapped";</script>
<script>
{ const s = document.createElement("script"); s.src = "${url('scripted.js')}"; ${scripted} document.body.append(s); }
fetch("${url('fetched.js')}"${options}).then((r) => { (window.ran ||= {}).fetched = r.ok; }, () => {});
</script>
</body></html>
`);
}

const out = process.argv[2];
if (out) {
  for (const lifetime of LIFETIMES) {
    build(out, controlDir(lifetime), false);
    for (const browser of BROWSERS) {
      for (const order of ORDERS) build(out, caseDir(lifetime, browser, order), true);
    }
  }
}

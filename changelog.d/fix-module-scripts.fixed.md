- **JavaScript module entry points no longer run twice.** `rewrite_javascript`
  and `extend_cache` renamed the `src` of `<script type="module">`. Browsers
  key modules by URL, so when a lazily loaded chunk imported the entry under
  its original name, the browser fetched and ran it a second time: apps built
  with Vite, Rollup and similar bundlers mounted twice and split their state.
  External module scripts now keep their URL; inline modules are still
  minified.

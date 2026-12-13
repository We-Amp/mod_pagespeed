- **JavaScript module entry points no longer run twice.** `rewrite_javascript`
  and `extend_cache` renamed the `src` of `<script type="module">`. Browsers
  key modules by URL, so when a lazily loaded chunk imported the entry under
  its original name, the browser fetched and ran it a second time: apps built
  with Vite, Rollup and similar bundlers mounted twice and split their state.
  External module scripts now keep their URL; inline modules are still
  minified.
- **`combine_javascript` no longer drops script attributes.** A combined
  script was written as a bare `<script>`, so `nomodule` was lost (legacy
  bundles then ran in modern browsers as well), and `id`, `data-*` and
  `crossorigin` vanished from the page, breaking widgets and analytics that
  read their configuration from `document.currentScript`. A script that
  carries any attribute other than `src`, `type` and `charset` is now left
  alone and is not combined with its neighbours.
